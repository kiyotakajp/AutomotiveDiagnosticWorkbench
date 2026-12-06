#include <adw/io/dbc_parser.hpp>

#include <algorithm>
#include <charconv>
#include <fstream>
#include <new>
#include <set>
#include <string_view>
#include <unordered_map>

namespace adw::io {
namespace {

using namespace std::literals;
using core::DbcMessageDefinition;
using core::DbcSignalDefinition;

bool space(char c) { return c == ' ' || c == '\t'; }
bool letter(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
bool digit(char c) { return c >= '0' && c <= '9'; }

bool valid_text(std::string_view bytes)
{
    for (std::size_t i = 0; i < bytes.size();) {
        const auto lead = static_cast<unsigned char>(bytes[i++]);
        if (lead < 0x80) {
            if ((lead < 0x20 && !space(static_cast<char>(lead))) || lead == 0x7f) {
                return false;
            }
            continue;
        }
        if (lead < 0xc2 || lead > 0xf4) {
            return false;
        }
        const unsigned tail = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
        if (bytes.size() - i < tail) {
            return false;
        }
        const auto second = static_cast<unsigned char>(bytes[i]);
        if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0)
            || (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90)) {
            return false;
        }
        for (unsigned n = 0; n < tail; ++n) {
            if ((static_cast<unsigned char>(bytes[i++]) & 0xc0) != 0x80) {
                return false;
            }
        }
    }
    return true;
}

class Cursor {
public:
    explicit Cursor(std::string_view text) : text_(text) {}

    bool take(char c)
    {
        trim();
        if (text_.empty() || text_.front() != c) {
            return false;
        }
        text_.remove_prefix(1);
        return true;
    }

    std::string_view word()
    {
        trim();
        if (text_.empty() || !letter(text_.front())) {
            return {};
        }
        std::size_t length = 1;
        while (length < text_.size() && (letter(text_[length]) || digit(text_[length]))) {
            ++length;
        }
        const auto result = text_.substr(0, length);
        text_.remove_prefix(length);
        return result;
    }

    template <typename Number>
    bool number(Number& result)
    {
        trim();
        if (text_.empty()) {
            return false;
        }
        const auto* first = text_.data();
        const auto* last = first + text_.size();
        if (*first == '+') {
            ++first;
            if (first == last || *first == '-') {
                return false;
            }
        }
        const auto [end, error] = std::from_chars(first, last, result);
        if (error != std::errc{} || (end != last && (letter(*end) || digit(*end) || *end == '.'))) {
            return false;
        }
        text_.remove_prefix(static_cast<std::size_t>(end - text_.data()));
        return true;
    }

    std::optional<std::string_view> quoted()
    {
        if (!take('"')) {
            return {};
        }
        for (std::size_t i = 0; i < text_.size(); ++i) {
            if (text_[i] == '"') {
                const auto result = text_.substr(0, i);
                text_.remove_prefix(i + 1);
                return result;
            }
            if (text_[i] == '\\') {
                if (++i == text_.size() || (text_[i] != '"' && text_[i] != '\\')) {
                    return {};
                }
            }
        }
        return {};
    }

    bool end() { trim(); return text_.empty(); }
    bool finish() { return take(';') && end(); }

    bool names(bool allow_empty = false)
    {
        if (allow_empty && end()) {
            return true;
        }
        do {
            if (word().empty()) {
                return false;
            }
        } while (take(','));
        return end();
    }

private:
    void trim()
    {
        while (!text_.empty() && space(text_.front())) {
            text_.remove_prefix(1);
        }
    }

    std::string_view text_;
};

std::string unescape(std::string_view text)
{
    std::string result;
    result.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\') {
            ++i;
        }
        result.push_back(text[i]);
    }
    return result;
}

bool multiplex_marker(std::string_view word)
{
    if (word == "M") {
        return true;
    }
    if (!word.starts_with('m')) {
        return false;
    }
    word.remove_prefix(1);
    if (word.ends_with('M')) {
        word.remove_suffix(1);
    }
    std::uint64_t value{};
    const auto [end, error] = std::from_chars(word.data(), word.data() + word.size(), value);
    return error == std::errc{} && end == word.data() + word.size();
}

// Namespace entries enumerate keywords and do not activate definitions.
constexpr std::array namespace_entries{
    "NS_DESC_"sv, "CM_"sv, "BA_DEF_"sv, "BA_"sv, "VAL_"sv, "CAT_DEF_"sv, "CAT_"sv, "FILTER"sv,
    "BA_DEF_DEF_"sv, "EV_DATA_"sv, "ENVVAR_DATA_"sv, "SGTYPE_"sv, "SGTYPE_VAL_"sv, "BA_DEF_SGTYPE_"sv,
    "BA_SGTYPE_"sv, "SIG_TYPE_REF_"sv, "VAL_TABLE_"sv, "SIG_GROUP_"sv, "SIG_VALTYPE_"sv,
    "SIGTYPE_VALTYPE_"sv, "BO_TX_BU_"sv, "BA_DEF_REL_"sv, "BA_REL_"sv, "BA_DEF_DEF_REL_"sv, "BU_SG_REL_"sv,
    "BU_EV_REL_"sv, "BU_BO_REL_"sv, "SG_MUL_VAL_"sv
};

struct AttributeValue {
    std::string value;
    std::size_t line{};
};

struct Attribute {
    std::string_view name;
    bool numeric{};
    bool declared{};
    std::optional<AttributeValue> default_value;
    std::optional<AttributeValue> assigned;
};

class Parser {
public:
    void line(std::string_view text, std::size_t number);
    [[nodiscard]] DbcLoadResult finish();

private:
    [[noreturn]] void fail(DbcLoadError code = DbcLoadError::syntax_error) const
    {
        throw DbcLoadIssue{code, line_};
    }
    void require(bool condition) const { if (!condition) { fail(); } }
    void notice(DbcNoticeCode code)
    {
        if (notices_.size() == dbc_max_notices) {
            fail(DbcLoadError::definition_limit);
        }
        notices_.push_back({code, line_});
    }

    void message(Cursor& row);
    void signal(Cursor& row);
    void labels(Cursor& row, DbcSignalDefinition* definition, bool allow_eof = false);
    void comment(Cursor& row) const;
    void attribute(Cursor& row, std::string_view keyword);
    void signal_value_type(Cursor& row);
    void extended_multiplexing(Cursor& row);
    DbcMessageDefinition& reference_message(std::uint32_t id);
    DbcSignalDefinition& reference_signal(DbcMessageDefinition& message, std::string_view name);

    std::vector<DbcMessageDefinition> messages_;
    std::unordered_map<std::uint32_t, std::size_t> message_ids_;
    std::optional<std::size_t> current_message_;
    std::set<std::pair<std::uint32_t, std::size_t>> signal_value_types_;
    std::size_t line_{};
    std::size_t signal_count_{};
    std::size_t label_count_{};
    bool in_namespace_{};
    std::optional<std::size_t> unterminated_labels_;
    std::vector<DbcNotice> notices_;
    std::array<Attribute, 3> attributes_{{{"BusType"}, {"ProtocolType"}, {"UseGMParameterIDs", true}}};
};

void Parser::message(Cursor& row)
{
    std::uint32_t raw{};
    require(row.number(raw));
    const auto name = row.word();
    unsigned size{};
    require(!name.empty() && row.take(':') && row.number(size) && !row.word().empty() && row.end());
    if (size > 64) {
        throw DbcLoadIssue{DbcLoadError::invalid_profile, line_, core::DbcDefinitionError::invalid_payload_size};
    }
    // DBC bit 31 distinguishes a 29-bit wire ID from a standard ID with the same numeric value.
    if ((raw & 0x60000000U) != 0) {
        throw DbcLoadIssue{DbcLoadError::invalid_profile, line_, core::DbcDefinitionError::invalid_identifier};
    }
    if (messages_.size() == dbc_max_messages) {
        fail(DbcLoadError::definition_limit);
    }
    if (!message_ids_.emplace(raw, messages_.size()).second) {
        throw DbcLoadIssue{DbcLoadError::invalid_profile, line_, core::DbcDefinitionError::duplicate_message};
    }
    current_message_ = messages_.size();
    const auto format = (raw & 0x80000000U) ? core::CanIdFormat::extended : core::CanIdFormat::standard;
    messages_.push_back({.key = {format, raw & 0x1fffffffU}, .name = std::string(name),
                         .payload_size = static_cast<std::uint8_t>(size), .line = line_});
}

void Parser::signal(Cursor& row)
{
    require(current_message_.has_value());
    auto& definitions = messages_[*current_message_].signals;
    if (signal_count_ == dbc_max_signals || definitions.size() == dbc_max_signals_per_message) {
        fail(DbcLoadError::definition_limit);
    }
    const auto name = row.word();
    require(!name.empty());
    const auto mux = row.word();
    require(mux.empty() || multiplex_marker(mux));

    unsigned start{}, length{};
    require(row.take(':') && row.number(start) && row.take('|') && row.number(length) && row.take('@'));
    const auto order = row.take('1') ? core::DbcByteOrder::intel : core::DbcByteOrder::motorola;
    if (order == core::DbcByteOrder::motorola) {
        require(row.take('0'));
    }
    const bool is_signed = row.take('-');
    require(is_signed || row.take('+'));
    if (start > 511 || length < 1 || length > 64) {
        throw DbcLoadIssue{DbcLoadError::invalid_profile, line_, core::DbcDefinitionError::invalid_signal};
    }

    DbcSignalDefinition definition{.name = std::string(name), .start_bit = static_cast<std::uint16_t>(start),
        .bit_length = static_cast<std::uint8_t>(length), .byte_order = order, .is_signed = is_signed,
        .line = line_, .multiplexed = !mux.empty()};
    require(row.take('(') && row.number(definition.factor) && row.take(',') && row.number(definition.offset)
        && row.take(')') && row.take('[') && row.number(definition.minimum) && row.take('|')
        && row.number(definition.maximum) && row.take(']'));
    const auto unit = row.quoted();
    require(unit.has_value() && row.names());
    definition.unit = unescape(*unit);
    definitions.push_back(std::move(definition));
    ++signal_count_;
}

DbcMessageDefinition& Parser::reference_message(std::uint32_t id)
{
    const auto found = message_ids_.find(id);
    require(found != message_ids_.end());
    return messages_[found->second];
}

DbcSignalDefinition& Parser::reference_signal(DbcMessageDefinition& message, std::string_view name)
{
    const auto result = std::ranges::find(message.signals, name, &DbcSignalDefinition::name);
    require(result != message.signals.end());
    return *result;
}

void Parser::labels(Cursor& row, DbcSignalDefinition* definition, bool allow_eof)
{
    const auto initial_count = label_count_;
    for (;;) {
        if (row.take(';')) {
            require(row.end() && label_count_ != initial_count);
            return;
        }
        if (row.end()) {
            require(allow_eof && label_count_ != initial_count);
            unterminated_labels_ = line_;
            return;
        }
        if (label_count_ == dbc_max_value_labels) {
            fail(DbcLoadError::definition_limit);
        }
        core::DbcRaw raw;
        std::uint64_t positive{};
        if (row.number(positive)) {
            raw = positive;
        } else {
            std::int64_t negative{};
            require(row.number(negative) && negative < 0);
            raw = negative;
        }
        const auto label = row.quoted();
        require(label.has_value());
        if (definition) {
            definition->labels.push_back({raw, unescape(*label), line_});
        }
        ++label_count_;
    }
}

void Parser::comment(Cursor& row) const
{
    const auto scope = row.word();
    if (scope == "BU_") {
        require(!row.word().empty());
    } else if (scope == "BO_" || scope == "SG_") {
        std::uint32_t target{};
        require(row.number(target) && (scope != "SG_" || !row.word().empty()));
    } else {
        require(scope.empty());
    }
    require(row.quoted().has_value() && row.finish());
}

void Parser::attribute(Cursor& row, std::string_view keyword)
{
    const auto name = row.quoted();
    if (!name) {
        fail(DbcLoadError::unsupported_attribute);
    }
    const auto found = std::ranges::find(attributes_, *name, &Attribute::name);
    if (found == attributes_.end()) {
        fail(DbcLoadError::unsupported_attribute);
    }
    if (keyword == "BA_DEF_") {
        require(!found->declared);
        const auto type = row.word();
        if (found->numeric) {
            std::int64_t minimum{}, maximum{};
            require(type == "INT" && row.number(minimum) && row.number(maximum) && minimum <= maximum);
        } else {
            require(type == "STRING");
        }
        require(row.finish());
        found->declared = true;
        return;
    }
    auto& slot = keyword == "BA_" ? found->assigned : found->default_value;
    require(found->declared && !slot);
    if (found->numeric) {
        std::int64_t value{};
        require(row.number(value) && row.finish());
        slot = AttributeValue{std::to_string(value), line_};
    } else {
        const auto value = row.quoted();
        require(value.has_value() && row.finish());
        slot = AttributeValue{unescape(*value), line_};
    }
}

void Parser::signal_value_type(Cursor& row)
{
    std::uint32_t id{};
    unsigned type{};
    require(row.number(id));
    auto& message = reference_message(id);
    auto& signal = reference_signal(message, row.word());
    require(row.take(':') && row.number(type) && type <= 2 && row.finish());
    require(signal_value_types_.emplace(id, static_cast<std::size_t>(&signal - message.signals.data())).second);
    require(type == 0 || signal.bit_length == (type == 1 ? 32 : 64));
    signal.unsupported_value_type = true;
}

void Parser::extended_multiplexing(Cursor& row)
{
    std::uint32_t id{};
    require(row.number(id));
    auto& definition = reference_message(id);
    auto& signal = reference_signal(definition, row.word());
    const auto& selector = reference_signal(definition, row.word());
    require(&selector != &signal);
    do {
        std::uint64_t low{}, high{};
        require(row.number(low) && row.take('-') && row.number(high) && low <= high);
    } while (row.take(','));
    require(row.finish());
    signal.multiplexed = true;
    definition.extended_multiplexing = true;
}

void Parser::line(std::string_view text, std::size_t number)
{
    line_ = number;
    if (text.ends_with('\r')) {
        text.remove_suffix(1);
    }
    if (line_ == 1 && text.starts_with("\xef\xbb\xbf")) {
        text.remove_prefix(3);
    }
    if (!valid_text(text)) {
        fail(DbcLoadError::invalid_encoding);
    }
    Cursor row(text);
    if (row.end()) {
        in_namespace_ = false;
        return;
    }
    if (unterminated_labels_) {
        throw DbcLoadIssue{DbcLoadError::syntax_error, *unterminated_labels_};
    }
    const auto keyword = row.word();
    if (in_namespace_ && space(text.front()) && row.end()
        && std::ranges::find(namespace_entries, keyword) != namespace_entries.end()) {
        return;
    }
    in_namespace_ = false;
    if (keyword == "BO_") {
        message(row);
        return;
    }
    if (keyword == "SG_") {
        signal(row);
        return;
    }
    current_message_.reset();

    if (keyword == "VERSION") {
        require(row.quoted().has_value() && row.end());
    } else if (keyword == "NS_" || keyword == "BS_") {
        require(row.take(':'));
        if (keyword == "BS_" && !row.end()) {
            unsigned speed{}, btr1{}, btr2{};
            require(row.number(speed) && row.take(':') && row.number(btr1) && row.take(',') && row.number(btr2));
        }
        require(row.end());
        in_namespace_ = keyword == "NS_";
    } else if (keyword == "BU_") {
        require(row.take(':'));
        while (!row.end()) {
            require(!row.word().empty());
        }
    } else if (keyword == "VAL_TABLE_") {
        require(!row.word().empty());
        labels(row, nullptr);
    } else if (keyword == "VAL_") {
        std::uint32_t id{};
        require(row.number(id));
        auto& message = reference_message(id);
        const auto name = row.word();
        require(!name.empty());
        const auto signal = std::ranges::find(message.signals, name, &DbcSignalDefinition::name);
        if (signal == message.signals.end()) {
            // A stale choice table can hide an incomplete message definition.
            message.unresolved_value_labels = true;
            notice(DbcNoticeCode::unresolved_value_labels);
            labels(row, nullptr, true);
        } else {
            labels(row, &*signal, true);
        }
    } else if (keyword == "CM_") {
        comment(row);
    } else if (keyword == "BO_TX_BU_") {
        std::uint32_t id{};
        require(row.number(id) && row.take(':'));
        reference_message(id);
        do {
            require(!row.word().empty());
        } while (row.take(','));
        require(row.finish());
    } else if (keyword == "BA_DEF_" || keyword == "BA_DEF_DEF_" || keyword == "BA_") {
        attribute(row, keyword);
    } else if (keyword == "SIG_VALTYPE_") {
        signal_value_type(row);
    } else if (keyword == "SG_MUL_VAL_") {
        extended_multiplexing(row);
    } else {
        fail(keyword.empty() ? DbcLoadError::syntax_error : DbcLoadError::unsupported_directive);
    }
}

DbcLoadResult Parser::finish()
{
    for (const auto& attribute : attributes_) {
        const auto& effective = attribute.assigned ? attribute.assigned : attribute.default_value;
        if (!effective) {
            continue;
        }
        const auto& value = effective->value;
        const bool supported = attribute.numeric ? value == "0"
            : value.empty() || value == "CAN" || (attribute.name == "ProtocolType" && value == "GMLAN");
        if (!supported) {
            return DbcLoadIssue{DbcLoadError::unsupported_attribute, effective->line};
        }
    }
    if (unterminated_labels_) {
        line_ = *unterminated_labels_;
        notice(DbcNoticeCode::value_labels_terminated_by_eof);
    }
    auto compiled = core::compile_profile(std::move(messages_));
    if (auto* profile = std::get_if<core::DbcProfile>(&compiled)) {
        return LoadedDbc{std::move(*profile), std::move(notices_)};
    }
    const auto issue = std::get<core::DbcDefinitionIssue>(compiled);
    const auto code = issue.code == core::DbcDefinitionError::resource_error
        ? DbcLoadError::resource_error : DbcLoadError::invalid_profile;
    return DbcLoadIssue{code, issue.line, issue.code};
}

} // namespace

DbcLoadResult load_dbc(const std::filesystem::path& path)
{
    return load_dbc(path, {});
}

DbcLoadResult load_dbc(const std::filesystem::path& path, const DbcLoadControl& control)
{
    using enum DbcLoadError;
    try {
        if (control.stop.stop_requested()) {
            return DbcLoadIssue{cancelled, 0};
        }
        std::error_code error;
        if (!std::filesystem::is_regular_file(path, error) || error) {
            return DbcLoadIssue{open_error, 0};
        }
        const auto size = std::filesystem::file_size(path, error);
        if (error) {
            return DbcLoadIssue{read_error, 0};
        }
        if (size > dbc_max_file_bytes) {
            return DbcLoadIssue{file_too_large, 0};
        }
        std::ifstream input(path, std::ios::binary);
        if (!input) {
            return DbcLoadIssue{open_error, 0};
        }
        Parser parser;
        std::array<char, 16 * 1024> block;
        std::string line;
        std::size_t offset{}, number = 1;
        while (input) {
            if (control.stop.stop_requested()) {
                return DbcLoadIssue{cancelled, 0};
            }
            input.read(block.data(), block.size());
            const auto bytes = static_cast<std::size_t>(input.gcount());
            if (bytes > dbc_max_file_bytes - offset) {
                return DbcLoadIssue{file_too_large, 0};
            }
            offset += bytes;
            std::string_view remaining(block.data(), bytes);
            if (control.bytes_read && !remaining.empty()) {
                control.bytes_read(remaining);
            }
            if (control.stop.stop_requested()) {
                return DbcLoadIssue{cancelled, 0};
            }
            while (!remaining.empty()) {
                const auto end = remaining.find('\n');
                const auto portion = remaining.substr(0, end);
                if (portion.size() > dbc_max_line_bytes - line.size()) {
                    return DbcLoadIssue{line_too_long, number};
                }
                line.append(portion);
                if (end == std::string_view::npos) {
                    break;
                }
                parser.line(line, number++);
                line.clear();
                remaining.remove_prefix(end + 1);
            }
        }
        if (input.bad() || !input.eof() || offset != size) {
            return DbcLoadIssue{read_error, number};
        }
        if (!line.empty()) {
            parser.line(line, number);
        }
        if (control.stop.stop_requested()) {
            return DbcLoadIssue{cancelled, 0};
        }
        auto result = parser.finish();
        if (control.stop.stop_requested()) {
            return DbcLoadIssue{cancelled, 0};
        }
        return result;
    } catch (const DbcLoadIssue& issue) {
        return issue;
    } catch (const std::bad_alloc&) {
        return DbcLoadIssue{resource_error, 0};
    }
}

} // namespace adw::io
