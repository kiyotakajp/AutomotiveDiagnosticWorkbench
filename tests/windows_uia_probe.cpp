// Separate native UIA client. The application remains free of UIA test code.
#include <windows.h>
#include <uiautomation.h>

#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

struct Release {
    void operator()(IUnknown* object) const { object->Release(); }
};

template <typename T>
using ComPtr = std::unique_ptr<T, Release>;

void check(HRESULT result, const char* action)
{
    if (FAILED(result)) {
        throw std::runtime_error(std::string(action) + " failed (HRESULT " + std::to_string(result) + ")");
    }
}

struct ComApartment {
    ComApartment() { check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "CoInitializeEx"); }
    ~ComApartment() { CoUninitialize(); }
};

struct AutomationString {
    BSTR value{};
    ~AutomationString() { SysFreeString(value); }

    std::wstring_view view() const { return value ? std::wstring_view(value, SysStringLen(value)) : std::wstring_view{}; }
};

std::string utf8(std::wstring_view value)
{
    if (value.empty()) return {};
    const auto count = static_cast<int>(value.size());
    const auto size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), count,
                                          nullptr, 0, nullptr, nullptr);
    if (size == 0) throw std::runtime_error("Invalid UI Automation text");
    std::string text(size, '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), count,
                             text.data(), size, nullptr, nullptr)) {
        throw std::runtime_error("Could not encode UI Automation text");
    }
    return text;
}

ComPtr<IUIAutomationElement> find_named(IUIAutomation* uia, IUIAutomationElement* root, const wchar_t* accessible_name, bool require_value = false)
{
    VARIANT name{};
    name.vt = VT_BSTR;
    name.bstrVal = SysAllocString(accessible_name);
    IUIAutomationCondition* condition_raw{};
    const auto result = uia->CreatePropertyCondition(UIA_NamePropertyId, name, &condition_raw);
    VariantClear(&name);
    check(result, "CreatePropertyCondition");
    const ComPtr<IUIAutomationCondition> condition(condition_raw);
    // A buddy label and its edit may have the same spoken name.
    ComPtr<IUIAutomationCondition> combined;
    if (require_value) {
        VARIANT available{};
        available.vt = VT_BOOL;
        available.boolVal = VARIANT_TRUE;
        IUIAutomationCondition* rawValue{};
        check(uia->CreatePropertyCondition(UIA_IsValuePatternAvailablePropertyId, available, &rawValue), "Value condition");
        const ComPtr<IUIAutomationCondition> value(rawValue);
        IUIAutomationCondition* rawCombined{};
        check(uia->CreateAndCondition(condition.get(), value.get(), &rawCombined), "Named value condition");
        combined.reset(rawCombined);
    }
    IUIAutomationElement* table_raw{};
    check(root->FindFirst(TreeScope_Subtree, require_value ? combined.get() : condition.get(), &table_raw), "Find named UIA element");
    if (!table_raw) {
        throw std::runtime_error("Named UIA element not found");
    }
    return ComPtr<IUIAutomationElement>(table_raw);
}

std::string cell_name(IUIAutomationGridPattern* grid, int row)
{
    IUIAutomationElement* raw{};
    check(grid->GetItem(row, 0, &raw), "Grid GetItem");
    const ComPtr<IUIAutomationElement> cell(raw);
    if (!cell) {
        throw std::runtime_error("Accessible cell unavailable");
    }
    AutomationString name;
    check(cell->get_CurrentName(&name.value), "Cell name");
    return utf8(name.view());
}

void print_binding(IUIAutomation* uia, IUIAutomationElement* root)
{
    VARIANT type{};
    type.vt = VT_I4;
    type.lVal = UIA_ButtonControlTypeId;
    IUIAutomationCondition* condition_raw{};
    check(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, type, &condition_raw), "Create button condition");
    const ComPtr<IUIAutomationCondition> condition(condition_raw);
    IUIAutomationElementArray* buttons_raw{};
    check(root->FindAll(TreeScope_Descendants, condition.get(), &buttons_raw), "Find buttons");
    const ComPtr<IUIAutomationElementArray> buttons(buttons_raw);
    int count{};
    check(buttons->get_Length(&count), "Button count");

    int bindings{};
    for (int index = 0; index < count; ++index) {
        IUIAutomationElement* button_raw{};
        check(buttons->GetElement(index, &button_raw), "Read button");
        const ComPtr<IUIAutomationElement> button(button_raw);
        AutomationString name;
        check(button->get_CurrentName(&name.value), "Button name");
        if (!name.view().starts_with(L"Bind to ")) {
            continue;
        }
        ++bindings;
        AutomationString accelerator, access;
        check(button->get_CurrentAcceleratorKey(&accelerator.value), "Binding accelerator");
        check(button->get_CurrentAccessKey(&access.value), "Binding access key");
        std::cout << "name=" << utf8(name.view()) << '\n'
                  << "accelerator=" << utf8(accelerator.view()) << '\n'
                  << "access=" << utf8(access.view()) << '\n';
    }
    if (bindings != 1) {
        throw std::runtime_error("Expected a single accessible interface binding button");
    }
}

void print_interval_fields(IUIAutomation* uia, IUIAutomationElement* dialog)
{
    IUIAutomationCondition* rawCondition{};
    check(uia->get_RawViewCondition(&rawCondition), "Raw View condition");
    const ComPtr<IUIAutomationCondition> condition(rawCondition);
    IUIAutomationElementArray* rawElements{};
    check(dialog->FindAll(TreeScope_Descendants, condition.get(), &rawElements), "Interval descendants");
    const ComPtr<IUIAutomationElementArray> elements(rawElements);
    int count{};
    check(elements->get_Length(&count), "Descendant count");
    for (int i = 0; i < count; ++i) {
        IUIAutomationElement* rawElement{};
        check(elements->GetElement(i, &rawElement), "Interval element");
        const ComPtr<IUIAutomationElement> element(rawElement);
        AutomationString id;
        check(element->get_CurrentAutomationId(&id.value), "Interval automation ID");
        auto field = id.view();
        field.remove_prefix(field.find_last_of(L'.') + 1);
        if (field.starts_with(L"interval")) {
            AutomationString name;
            check(element->get_CurrentName(&name.value), "Interval field name");
            std::cout << utf8(field) << '=' << utf8(name.view()) << '\n';
        }
    }
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    try {
        if (argc != 3) {
            throw std::runtime_error("Usage: adw_windows_uia_probe HWND interval|grid|last|inspect|statistics|signals|comparison|binding|name=text|value=text");
        }
        const ComApartment com;
        IUIAutomation* uia_raw{};
        check(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
                               IID_PPV_ARGS(&uia_raw)), "CoCreateInstance");
        const ComPtr<IUIAutomation> uia(uia_raw);
        const auto window = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(std::stoull(argv[1])));
        const std::wstring_view operation = argv[2];
        IUIAutomationElement* root_raw{};
        check(uia->ElementFromHandle(window, &root_raw), "ElementFromHandle");
        const ComPtr<IUIAutomationElement> root(root_raw);
        if (operation == L"interval") {
            print_interval_fields(uia.get(), root.get());
            return 0;
        }
        if (operation == L"binding") {
            print_binding(uia.get(), root.get());
            return 0;
        }
        if (operation.starts_with(L"name=")) {
            const std::wstring expected(operation.substr(5));
            const auto element = find_named(uia.get(), root.get(), expected.c_str());
            AutomationString name;
            BOOL enabled{};
            check(element->get_CurrentName(&name.value), "Read name");
            check(element->get_CurrentIsEnabled(&enabled), "Read enabled state");
            std::cout << "name=" << utf8(name.view()) << "\nenabled=" << (enabled ? 1 : 0) << '\n';
            return 0;
        }
        if (operation.starts_with(L"value=")) {
            const std::wstring name(operation.substr(6));
            const auto element = find_named(uia.get(), root.get(), name.c_str(), true);
            IUIAutomationValuePattern* pattern_raw{};
            check(element->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(&pattern_raw)), "Get value pattern");
            const ComPtr<IUIAutomationValuePattern> pattern(pattern_raw);
            if (!pattern) {
                throw std::runtime_error("Value pattern unavailable");
            }
            AutomationString value;
            check(pattern->get_CurrentValue(&value.value), "Read value");
            std::cout << utf8(value.view()) << '\n';
            return 0;
        }
        const auto* table_name = operation == L"statistics" ? L"CAN traffic statistics"
            : operation == L"comparison" ? L"Traffic comparison by interface, format and CAN ID"
            : operation == L"signals" ? L"Decoded CAN signals" : L"Imported CAN frames";
        const auto table = find_named(uia.get(), root.get(), table_name);
        IUIAutomationGridPattern* grid_raw{};
        check(table->GetCurrentPatternAs(UIA_GridPatternId, IID_PPV_ARGS(&grid_raw)), "Get grid pattern");
        const ComPtr<IUIAutomationGridPattern> grid(grid_raw);
        if (!grid) {
            throw std::runtime_error("Grid pattern unavailable");
        }
        int rows{}, columns{};
        check(grid->get_CurrentRowCount(&rows), "Grid row count");
        check(grid->get_CurrentColumnCount(&columns), "Grid column count");
        std::cout << "rows=" << rows << " columns=" << columns << std::endl;
        if (operation == L"last" || operation == L"inspect" || operation == L"statistics" || operation == L"signals" || operation == L"comparison") {
            IUIAutomationTreeWalker* walker_raw{};
            check(operation == L"comparison" ? uia->get_ControlViewWalker(&walker_raw) : uia->get_RawViewWalker(&walker_raw),
                  "Get tree walker");
            const ComPtr<IUIAutomationTreeWalker> walker(walker_raw);
            IUIAutomationElement* last_raw{};
            check(walker->GetLastChildElement(table.get(), &last_raw), "GetLastChildElement");
            const ComPtr<IUIAutomationElement> last(last_raw);
            if (!last) {
                throw std::runtime_error("Table has no accessible child");
            }
            std::cout << "last=ok\n";
            if (operation == L"comparison") {
                AutomationString name;
                check(last->get_CurrentName(&name.value), "Last comparison cell name");
            }
            if (operation != L"last") {
                std::cout << "first=" << cell_name(grid.get(), 0)
                          << " end=" << cell_name(grid.get(), rows - 1) << '\n';
            }
        } else if (operation != L"grid") {
            throw std::runtime_error("Unknown UIA operation");
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
