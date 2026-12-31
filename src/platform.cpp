#include "platform.hpp"

#include <cmath>
#include <commdlg.h>
#include <winspool.h>

#include <algorithm>
#include <cstdlib>
#include <cwctype>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <system_error>

namespace slate {

const std::array<Command, actionCount> commands{{
    {L"New", L"New", {control, 'N'}, true},
    {L"Open", L"Open…", {control, 'O'}, true},
    {L"Save", L"Save", {control, 'S'}, true},
    {L"SaveAs", L"Save As…", {control | shift, 'S'}, true},
    {L"Print", L"Print…", {control, 'P'}, true},
    {L"PDF", L"Export PDF…", {}, false},
    {L"Undo", L"Undo", {control, 'Z'}, true},
    {L"Redo", L"Redo", {control, 'Y'}, true},
    {L"Cut", L"Cut", {control, 'X'}, false},
    {L"Copy", L"Copy", {control, 'C'}, false},
    {L"Paste", L"Paste", {control, 'V'}, false},
    {L"PasteInline", L"Paste inline", {control | shift, 'V'}, false},
    {L"PastePlace", L"Paste & Place", {control | alt, 'V'}, false},
    {L"SelectAll", L"Select All", {control, 'A'}, true},
    {L"Delete", L"Delete", {0, VK_DELETE}, false},
    {L"Indent", L"Increase indent", {0, VK_TAB}, false},
    {L"Outdent", L"Decrease indent", {shift, VK_TAB}, false},
    {L"Properties", L"Properties", {}, false},
    {L"View", L"Switch View", {control | shift, 'P'}, true},
    {L"Structure", L"Move Structure…", {}, false},
    {L"MoveUp", L"Move Group Up", {control | shift, VK_UP}, true},
    {L"MoveDown", L"Move Group Down", {control | shift, VK_DOWN}, true},
    {L"EmDash", L"Em Dash (—)", {control | alt, VK_OEM_MINUS}, true},
    {L"EnDash", L"En Dash (–)", {control | alt | shift, VK_OEM_MINUS}, true},
    {L"NonbreakingSpace", L"Nonbreaking Space", {control | shift, VK_SPACE}, true},
    {L"Settings", L"Settings…", {}, false},
    {L"Close", L"Exit", {}, false},
    {L"Liquify", L"Liquify", {}, false},
    {L"LiquifyAll", L"Liquify all paragraphs", {}, false},
    {L"BakeWrapping", L"Bake in wrapping", {}, false},
    {L"BakeAll", L"Bake in all wrapping", {}, false},
    {L"CutPlace", L"Place", {control | alt, 'X'}, false},
    {L"EraseCells", L"Clear cells", {alt, VK_DELETE}, false},
    {L"LiquifyParagraphs", L"Liquify paragraphs", {}, false},
    {L"RewrapAll", L"Rewrap all paragraphs", {}, false},
    {L"NewWindow", L"New window", {control | shift, 'N'}, true},
    {L"Revert", L"Revert to last save", {}, false},
    {L"Find", L"Find/Replace", {control, 'F'}, true},
    {L"Replace", L"Replace", {control, 'H'}, true},
    {L"InsertSymbol", L"Insert symbol", {}, true},
}};

namespace {
std::wstring trim(const std::wstring& text) {
    const auto first = text.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) return {};
    return text.substr(first, text.find_last_not_of(L" \t\r\n") - first + 1);
}

const std::array<std::pair<UINT, const wchar_t*>, 13> namedKeys{{
    {VK_OEM_MINUS, L"-"}, {VK_OEM_PLUS, L"="}, {VK_OEM_COMMA, L","}, {VK_OEM_PERIOD, L"."},
    {VK_SPACE, L"Space"}, {VK_UP, L"Up"}, {VK_DOWN, L"Down"}, {VK_LEFT, L"Left"},
    {VK_RIGHT, L"Right"}, {VK_HOME, L"Home"}, {VK_END, L"End"}, {VK_DELETE, L"Delete"}, {VK_TAB, L"Tab"},
}};

std::wstring lower(std::wstring text) {
    for (auto& ch : text) ch = static_cast<wchar_t>(std::towlower(ch));
    return text;
}

std::wstring fromUtf8(std::string_view bytes) {
    if (bytes.empty()) return {};
    if (bytes.size() > static_cast<std::size_t>(INT_MAX)) throw std::runtime_error("File is too large.");
    const auto length = static_cast<int>(bytes.size());
    const auto count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), length, nullptr, 0);
    if (!count) throw std::runtime_error("The file is not valid UTF-8 or BOM-marked UTF-16.");
    std::wstring result(static_cast<std::size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), length, result.data(), count);
    return result;
}

std::string toUtf8(std::wstring_view text) {
    if (text.empty()) return {};
    if (text.size() > static_cast<std::size_t>(INT_MAX)) throw std::runtime_error("File is too large.");
    const auto length = static_cast<int>(text.size());
    const auto count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, nullptr, 0, nullptr, nullptr);
    if (!count) throw std::runtime_error("The document contains invalid Unicode.");
    std::string bytes(static_cast<std::size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, bytes.data(), count, nullptr, nullptr);
    return bytes;
}

[[noreturn]] void systemError(const char* operation) {
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), operation);
}

void replaceBytes(const std::filesystem::path& path, std::string_view bytes, const Progress& progress = {}) {
    auto temporary = path;
    temporary += L".";
    temporary += std::to_wstring(GetCurrentProcessId());
    temporary += L"-";
    temporary += std::to_wstring(GetTickCount64());
    temporary += L".tmp";
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) systemError("Could not create a temporary file");
    try {
        const auto total = bytes.size();
        while (!bytes.empty()) {
            const auto chunk = static_cast<DWORD>(std::min<std::size_t>(bytes.size(), 1u << 20));
            DWORD written = 0;
            if (!WriteFile(file, bytes.data(), chunk, &written, nullptr) || written != chunk) {
                systemError("Could not write the file");
            }
            bytes.remove_prefix(written);
            if (progress) progress(150 + static_cast<int>(800.0 * (total - bytes.size()) / total));
        }
        if (!FlushFileBuffers(file)) systemError("Could not flush the file");
        CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
        if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            systemError("Could not replace the file");
        }
    } catch (...) {
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        DeleteFileW(temporary.c_str());
        throw;
    }
}

void checkUtf16(std::wstring_view text) {
    for (Offset index = 0; index < text.size(); ++index) {
        const auto unit = text[index];
        if (unit >= 0xd800 && unit <= 0xdbff) {
            if (++index == text.size() || text[index] < 0xdc00 || text[index] > 0xdfff) {
                throw std::runtime_error("The file contains an incomplete UTF-16 surrogate pair.");
            }
        } else if (unit >= 0xdc00 && unit <= 0xdfff) {
            throw std::runtime_error("The file contains an unmatched UTF-16 surrogate.");
        }
    }
}

int CALLBACK fontFound(const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM result) {
    *reinterpret_cast<bool*>(result) = true;
    return 0;
}

const wchar_t* editorFamily() {
    static const auto family = []() -> const wchar_t* {
        const auto dc = GetDC(nullptr);
        for (const auto candidate : {L"Courier New", L"Consolas", L"Lucida Console", L"Cascadia Mono", L"Liberation Mono"}) {
            LOGFONTW filter{};
            filter.lfCharSet = DEFAULT_CHARSET;
            lstrcpynW(filter.lfFaceName, candidate, LF_FACESIZE);
            bool found = false;
            EnumFontFamiliesExW(dc, &filter, fontFound, reinterpret_cast<LPARAM>(&found), 0);
            if (found) {
                ReleaseDC(nullptr, dc);
                return candidate;
            }
        }
        ReleaseDC(nullptr, dc);
        return L"Courier";
    }();
    return family;
}

} // namespace

std::wstring chordName(Chord chord) {
    if (!chord.key) return {};
    std::wstring name;
    if (chord.modifiers & control) name += L"Ctrl+";
    if (chord.modifiers & alt) name += L"Alt+";
    if (chord.modifiers & shift) name += L"Shift+";
    for (const auto& [key, label] : namedKeys) {
        if (key == chord.key) return name + label;
    }
    if (chord.key >= VK_F1 && chord.key <= VK_F12) return name + L"F" + std::to_wstring(chord.key - VK_F1 + 1);
    return name + static_cast<wchar_t>(chord.key);
}

std::optional<Chord> parseChord(std::wstring text) {
    text = trim(text);
    if (text.empty()) return Chord{};
    Chord chord;
    for (auto plus = text.find(L'+'); plus != std::wstring::npos; plus = text.find(L'+')) {
        const auto modifier = lower(trim(text.substr(0, plus)));
        const unsigned flag = modifier == L"ctrl" ? control : modifier == L"alt" ? alt : modifier == L"shift" ? shift : 0;
        if (!flag || chord.modifiers & flag) return std::nullopt;
        chord.modifiers |= flag;
        text.erase(0, plus + 1);
    }
    text = lower(trim(text));
    if (text.size() == 1 && ((text[0] >= L'a' && text[0] <= L'z') || (text[0] >= L'0' && text[0] <= L'9'))) {
        chord.key = static_cast<UINT>(std::towupper(text[0]));
    }
    for (const auto& [key, label] : namedKeys) {
        if (text == lower(label)) chord.key = key;
    }
    for (UINT key = VK_F1; key <= VK_F12; ++key) {
        if (text == L"f" + std::to_wstring(key - VK_F1 + 1)) chord.key = key;
    }
    if (!chord.key || (!chord.modifiers && (chord.key < VK_F1 || chord.key > VK_F12))) return std::nullopt;
    return chord;
}

bool matches(Chord chord, UINT key, unsigned modifiers) {
    if ((chord.key == VK_OEM_MINUS && key == VK_SUBTRACT) || (chord.key == VK_OEM_PLUS && key == VK_ADD)) key = chord.key;
    return chord.key != 0 && chord.key == key && chord.modifiers == modifiers;
}

namespace {
std::optional<StructureAnalysis> readAnalysisRules(std::wistream& data) {
    StructureAnalysis parsed;
    data >> parsed.uppercasePercent >> parsed.shortWords >> parsed.firstBonus >> parsed.orderSize >>
        parsed.cap >> parsed.capEnabled;
    if (!data) return {};
    const auto following = static_cast<std::size_t>(StructureFactor::followingBlanks);
    const auto readFactor = [&](std::size_t factor) {
        bool enabled;
        std::wstring multiplier;
        if (!(data >> enabled >> multiplier)) return false;
        const auto value = parseMultiplier(multiplier);
        if (!value) return false;
        parsed.enabled[factor] = enabled;
        parsed.multipliers[factor] = *value;
        return true;
    };
    for (std::size_t n = 0; n + 1 < following; ++n)
        if (!readFactor(n)) return {};
    if (data >> std::ws; data.eof()) {
        // Presets written before the opening-number rule had five factors.
        parsed.enabled[following - 1] = parsed.enabled[2];
        parsed.multipliers[following - 1] = 10;
    } else if (!readFactor(following - 1)) return {};

    unsigned numberCharacters;
    if (data >> numberCharacters) parsed.numberCharacters = std::clamp(numberCharacters, 1u, 1000u);
    if (data >> std::ws; !data.eof() && data) {
        if (!readFactor(following)) return {};
        for (std::size_t n = 0; n < parsed.blankCaps.size(); ++n) {
            std::wstring cap;
            if (!(data >> parsed.blankCapEnabled[n] >> cap)) return {};
            const auto value = parseMultiplier(cap);
            if (!value || *value <= 0) return {};
            parsed.blankCaps[n] = *value;
        }
    } else {
        // Older saved presets keep their original, uncapped scores.
        parsed.enabled[following] = false;
        parsed.blankCapEnabled.fill(false);
    }
    parsed.uppercasePercent = std::min(parsed.uppercasePercent, 100u);
    parsed.shortWords = std::clamp(parsed.shortWords, 1u, 1000u);
    parsed.firstBonus = std::min(parsed.firstBonus, 1000u);
    parsed.orderSize = std::clamp(parsed.orderSize, 1u, 1000u);
    parsed.cap = std::clamp(parsed.cap, 1u, 1000u);
    return parsed;
}

void writeAnalysisRules(std::wostream& line, const StructureAnalysis& rules) {
    line << rules.uppercasePercent << L' ' << rules.shortWords << L' ' << rules.firstBonus <<
        L' ' << rules.orderSize << L' ' << rules.cap << L' ' << rules.capEnabled;
    const auto writeFactor = [&](std::size_t factor) {
        line << L' ' << rules.enabled[factor] << L' ' << formatTenths(rules.multipliers[factor]);
    };
    const auto following = static_cast<std::size_t>(StructureFactor::followingBlanks);
    for (std::size_t n = 0; n < following; ++n) writeFactor(n);
    line << L' ' << rules.numberCharacters;
    writeFactor(following);
    for (std::size_t n = 0; n < rules.blankCaps.size(); ++n)
        line << L' ' << rules.blankCapEnabled[n] << L' ' << formatTenths(rules.blankCaps[n]);
}
} // namespace

std::wstring colorHex(COLORREF color) {
    constexpr wchar_t digits[] = L"0123456789ABCDEF";
    std::wstring result = L"#000000";
    const std::array channels{GetRValue(color), GetGValue(color), GetBValue(color)};
    for (std::size_t n = 0; n < channels.size(); ++n) {
        result[1 + n * 2] = digits[channels[n] >> 4];
        result[2 + n * 2] = digits[channels[n] & 15];
    }
    return result;
}

std::optional<COLORREF> parseColor(std::wstring_view text) {
    if (text.starts_with(L'#')) text.remove_prefix(1);
    if (text.size() != 6) return {};
    unsigned value = 0;
    for (const auto digit : text) {
        if (digit >= L'0' && digit <= L'9') value = value * 16 + (digit - L'0');
        else if (digit >= L'a' && digit <= L'f') value = value * 16 + (digit - L'a' + 10);
        else if (digit >= L'A' && digit <= L'F') value = value * 16 + (digit - L'A' + 10);
        else return {};
    }
    return RGB(value >> 16, (value >> 8) & 255, value & 255);
}

Palette ThemeSettings::adjusted() const {
    if (!hue && !brightness && !contrast) return base;
    auto adjusted = base;
    const auto gain = std::exp2(contrast / 50.0);
    for (const auto& field : themeColors) {
        const auto color = base.*field.value;
        std::array channels{static_cast<double>(GetRValue(color)), static_cast<double>(GetGValue(color)),
            static_cast<double>(GetBValue(color))};
        const auto min = *std::min_element(channels.begin(), channels.end());
        const auto max = *std::max_element(channels.begin(), channels.end());
        const auto chroma = max - min;
        if (chroma && hue) {
            double sector = max == channels[0] ? (channels[1] - channels[2]) / chroma :
                max == channels[1] ? 2 + (channels[2] - channels[0]) / chroma :
                4 + (channels[0] - channels[1]) / chroma;
            sector = std::fmod(sector + hue / 60.0 + 12.0, 6.0);
            const auto part = chroma * (1 - std::abs(std::fmod(sector, 2.0) - 1));
            const std::array values{
                std::array{chroma, part, 0.0}, std::array{part, chroma, 0.0}, std::array{0.0, chroma, part},
                std::array{0.0, part, chroma}, std::array{part, 0.0, chroma}, std::array{chroma, 0.0, part}};
            channels = values[static_cast<std::size_t>(sector)];
            for (auto& channel : channels) channel += min;
        }
        const auto channel = [&](double value) {
            return static_cast<int>(std::lround(std::clamp((value - 127.5) * gain + 127.5 + brightness * 2.55, 0.0, 255.0)));
        };
        adjusted.*field.value = RGB(channel(channels[0]), channel(channels[1]), channel(channels[2]));
    }
    return adjusted;
}

Settings::Settings() {
    analysisPresets = {{L"Balanced", {}}};
    for (std::size_t i = 0; i < commands.size(); ++i) keys[i] = commands[i].shortcut;
}

constexpr std::array<std::wstring_view, selectionCount> selectionKeys{
    L"CountCharacters", L"CountWords", L"CountLines", L"CountParagraphs", L"CountPages"};

Settings Settings::load(const std::filesystem::path& path) {
    Settings settings;
    std::ifstream input(path, std::ios::binary);
    if (!input) return settings;
    const std::string bytes(std::istreambuf_iterator<char>{input}, {});
    std::wistringstream lines(fromUtf8(bytes));
    bool section = false, currentPresetList = false, newWindowShortcut = false;
    for (std::wstring line; std::getline(lines, line);) {
        line = trim(line);
        if (!line.empty() && line.front() == L'[') {
            section = line == L"[CleanSlate]";
            continue;
        }
        const auto equals = line.find(L'=');
        if (!section || equals == std::wstring::npos) continue;
        const auto name = trim(line.substr(0, equals));
        const auto value = trim(line.substr(equals + 1));
        if (name.starts_with(L"ThemeLight") || name.starts_with(L"ThemeDark")) {
            const bool lightTheme = name.starts_with(L"ThemeLight");
            auto& theme = settings.themes[lightTheme ? 0 : 1];
            const auto field = std::wstring_view(name).substr(lightTheme ? 10 : 9);
            const auto setAdjustment = [&](int& result, int limit) {
                wchar_t* end{};
                const auto number = std::wcstol(value.c_str(), &end, 10);
                if (end != value.c_str() && !*end) result = static_cast<int>(std::clamp(number, -static_cast<long>(limit),
                    static_cast<long>(limit)));
            };
            if (field == L"Hue") setAdjustment(theme.hue, 180);
            else if (field == L"Brightness") setAdjustment(theme.brightness, 100);
            else if (field == L"Contrast") setAdjustment(theme.contrast, 100);
            else if (const auto color = parseColor(value)) {
                for (const auto& option : themeColors)
                    if (field == option.key) theme.base.*option.value = *color;
            }
        }
        else if (name == L"PreviewTheme") settings.previewTheme = value != L"Off";
        else if (name == L"Theme") {
            settings.systemTheme = value == L"System";
            if (!settings.systemTheme) settings.dark = value != L"Light";
        }
        else if (name == L"View") settings.paged = value == L"Paged";
        else if (name == L"PlainPageBreaks") settings.plainPageBreaks = value == L"On";
        else if (name == L"PreserveInlineTabs") settings.preserveInlineTabs = value == L"On";
        else if (name == L"PreserveNewlineTabs") settings.preserveNewlineTabs = value != L"Off";
        else if (name == L"SoftBreakSpace") settings.softBreakSpace = value == L"ZeroWidth" ? SoftBreakSpace::zeroWidth :
            value == L"Regular" ? SoftBreakSpace::regular : SoftBreakSpace::nonBreaking;
        else if (name == L"FormattingSigns") settings.formattingSigns = value == L"Off" ? CountVisibility::hidden :
            value == L"Always" ? CountVisibility::always : CountVisibility::selection;
        else if (name == L"Wrap") settings.wrap = value != L"Off";
        else if (name == L"WrapSnap") {
            if (value == L"Always") settings.wrapSnap = WrapSnap::always;
            else if (value == L"Never") settings.wrapSnap = WrapSnap::never;
            else if (value == L"PageWidth") settings.wrapSnap = WrapSnap::pageWidth;
        }
        else if (name == L"Header") {
            if (value == L"Fade") settings.headerAnimation = HeaderAnimation::fade;
            else if (value == L"Slide") settings.headerAnimation = HeaderAnimation::slide;
            else settings.headerAnimation = HeaderAnimation::gradual;
        }
        else if (name == L"Pin") settings.pin = value == L"On";
        else if (name == L"ShowHandles") settings.showHandles = value == L"Always";
        else if (name == L"HideHeaderInCleanMode") settings.hideHeader = value != L"Off";
        else if (name == L"HideStatusInCleanMode") settings.hideStatus = value == L"On";
        else if (name == L"CleanOnMaximize") settings.cleanOnMaximize = value != L"Off";
        else if (name == L"DefaultCleanMode") settings.defaultClean = value == L"On";
        else if (name == L"CombinePartialParagraphs") settings.workflow.combinePartial = value != L"Off";
        else if (name == L"SmartInlineMerger") settings.workflow.smartMerge = value != L"Off";
        else if (name == L"MergeHyphenatedBreaks") settings.workflow.mergeHyphenatedBreaks = value != L"Off";
        else if (name == L"SelectParentOnDoubleClick") settings.workflow.selectParentOnDoubleClick = value != L"Off";
        else if (name == L"MinimumWindowedMargin") settings.minimumWindowedMargin = value != L"Off";
        else if (name == L"HiddenSectionBlock") settings.workflow.hiddenBlock = value != L"Off";
        else if (name == L"HiddenSectionInfo") settings.workflow.hiddenInfo = value == L"On";
        else if (name == L"EditedParagraphs") settings.workflow.changedParagraphs = value == L"On";
        else if (name == L"HierarchyScore") settings.hierarchyScore = value == L"Off" ? CountVisibility::hidden :
            value == L"Always" ? CountVisibility::always : CountVisibility::selection;
        else if (name == L"DragCollapsePercent")
            settings.workflow.dragCollapsePercent = static_cast<int>(std::clamp(std::wcstol(value.c_str(), nullptr, 10), 1L, 100L));
        else if (name == L"ToolbarPosition")
            settings.toolbar.position = value == L"WorkspaceEdge" ? ToolbarPosition::workspaceEdge : ToolbarPosition::followWrapping;
        else if (name == L"ToolbarOffset") {
            wchar_t* end = nullptr;
            const auto offset = std::wcstol(value.c_str(), &end, 10);
            if (end != value.c_str() && !*end) settings.toolbar.offset = static_cast<int>(std::clamp(offset, 0L, 1000L));
        } else if (name == L"ToolPanelOutlines" && (value == L"On" || value == L"Off"))
            settings.toolbar.outlined = value == L"On";
        else if (name == L"ToolbarOrder" || name == L"HiddenTools") {
            std::wistringstream tokens(value);
            std::array<bool, toolCount> seen{};
            std::size_t next = 0;
            for (std::wstring token; std::getline(tokens, token, L',');) {
                const auto item = std::find(toolKeys.begin(), toolKeys.end(), trim(token));
                if (item == toolKeys.end()) continue;
                const auto n = static_cast<std::size_t>(item - toolKeys.begin());
                if (seen[n]) continue;
                seen[n] = true;
                if (name == L"ToolbarOrder") settings.toolbar.order[next++] = static_cast<Tool>(n);
                else settings.toolbar.visible[n] = false;
            }
            if (name == L"ToolbarOrder")
                for (std::size_t n = 0; n < toolCount; ++n)
                    if (!seen[n]) settings.toolbar.order[next++] = static_cast<Tool>(n);
        }
        else if (name == L"AnalysisPreset") {
            std::wistringstream data(value);
            if (!value.empty() && value.front() == L'"') data >> std::quoted(settings.analysisPreset);
            else {
                const auto legacy = std::wcstol(value.c_str(), nullptr, 10);
                settings.analysisPreset = legacy == 0 ? L"Balanced" : L"";
            }
        }
        else if (name == L"StructureAnalysis") {
            std::wistringstream data(value);
            if (const auto rules = readAnalysisRules(data)) settings.analysis = *rules;
        }
        else if (name == L"AnalysisPresetList") currentPresetList = value == L"3";
        else if (name == L"AnalysisPresetEntry") {
            std::wistringstream data(value);
            std::wstring presetName;
            if (data >> std::quoted(presetName); !presetName.empty()) {
                const auto duplicate = std::find_if(settings.analysisPresets.begin(), settings.analysisPresets.end(),
                    [&](const AnalysisPreset& preset) { return preset.name == presetName; });
                constexpr std::wstring_view retired[]{L"Blank lines", L"Headings", L"Prose", L"Screenplay"};
                const auto builtIn = std::find(std::begin(retired), std::end(retired), presetName);
                if (const auto rules = readAnalysisRules(data); rules && duplicate == settings.analysisPresets.end() &&
                    (currentPresetList || builtIn == std::end(retired)))
                    settings.analysisPresets.push_back({std::move(presetName), *rules});
            }
        }
        else if (name == L"Zoom" || name == L"WrapColumns" || name == L"Margin" || name == L"PagePadding" || name == L"InterfaceFadeRadius" ||
                 name == L"ChromeHideDelayMs" || name == L"ChromeFadeMs" || name == L"ChromeOpacityPercent" ||
                 name == L"WrapPadding" || name == L"WrapSnapOffset" || name == L"BusyCursorSize" ||
                 name == L"BusyCursorPeriodMs" || name == L"BusyCursorX" || name == L"BusyCursorY") {
            wchar_t* end{};
            const auto number = std::wcstol(value.c_str(), &end, 10);
            if (end != value.c_str() && *end == 0) {
                if (name == L"Zoom") settings.zoom = static_cast<int>(std::clamp(number, 25L, 200L));
                else if (name == L"WrapColumns") settings.wrapColumns = static_cast<int>(std::clamp(number, 0L, 100000L));
                else if (name == L"WrapPadding") settings.wrapPadding = static_cast<int>(std::clamp(number, 0L, 96L));
                else if (name == L"WrapSnapOffset") settings.wrapSnapOffset = static_cast<int>(std::clamp(number, 0L, 100000L));
                else if (name == L"BusyCursorSize") settings.busyCursor.size = static_cast<int>(std::clamp(number, 8L, 48L));
                else if (name == L"BusyCursorPeriodMs") settings.busyCursor.periodMs = static_cast<int>(std::clamp(number, 250L, 12000L));
                else if (name == L"BusyCursorX") settings.busyCursor.x = static_cast<int>(std::clamp(number, -48L, 72L));
                else if (name == L"BusyCursorY") settings.busyCursor.y = static_cast<int>(std::clamp(number, -48L, 72L));
                else if (name == L"Margin") settings.margin = static_cast<int>(std::clamp(number, 0L, 333L));
                else if (name == L"PagePadding") settings.pagePadding = static_cast<int>(std::clamp(number, 4L, 96L));
                else if (name == L"InterfaceFadeRadius")
                    settings.fadeRadius = static_cast<int>(std::clamp<long>(number, minFadeRadius, maxFadeRadius));
                else if (name == L"ChromeHideDelayMs") settings.chromeDelayMs = static_cast<int>(std::clamp(number, 0L, 3600000L));
                else if (name == L"ChromeFadeMs") settings.chromeFadeMs = static_cast<int>(std::clamp(number, 0L, 10000L));
                else settings.chromeOpacityPercent = static_cast<int>(std::clamp(number, 10L, 100L));
            }
        }
        else {
            const auto count = std::find(selectionKeys.begin(), selectionKeys.end(), name);
            if (count != selectionKeys.end()) {
                settings.selectionCounts[count - selectionKeys.begin()] = value == L"Off" ? CountVisibility::hidden :
                    value == L"Always" ? CountVisibility::always : CountVisibility::selection;
                continue;
            }
            for (std::size_t i = 0; i < commands.size(); ++i) {
                if (commands[i].configurable && name == commands[i].name) {
                    if (const auto parsed = parseChord(value)) {
                        settings.keys[i] = *parsed;
                        if (i == index(Action::newWindow)) newWindowShortcut = true;
                    }
                    break;
                }
            }
        }
    }
    if (!newWindowShortcut) {
        const auto newWindow = index(Action::newWindow);
        for (std::size_t n = 0; n < settings.keys.size(); ++n) {
            if (n != newWindow && settings.keys[n] == settings.keys[newWindow]) {
                settings.keys[newWindow] = {};
                break;
            }
        }
    }
    StructureAnalysis formerBalanced;
    formerBalanced.shortWords = 10;
    if (settings.analysisPreset == L"Balanced" && settings.analysis == formerBalanced)
        settings.analysis = {};
    formerBalanced.blankCaps.fill(30);
    if (settings.analysisPreset == L"Balanced" && settings.analysis == formerBalanced)
        settings.analysis = {};
    return settings;
}

bool Settings::save(const std::filesystem::path& path) const {
    std::wstring changes;
    if (systemTheme) changes += L"Theme=System\r\n";
    else if (!dark) changes += L"Theme=Light\r\n";
    if (!previewTheme) changes += L"PreviewTheme=Off\r\n";
    for (std::size_t i = 0; i < themes.size(); ++i) {
        const auto prefix = std::wstring(i ? L"ThemeDark" : L"ThemeLight");
        const auto& theme = themes[i];
        const auto& defaults = i ? slate::dark : slate::light;
        for (const auto& field : themeColors) {
            const auto color = theme.base.*field.value;
            if (color != defaults.*field.value) changes += prefix + field.key + L"=" + colorHex(color) + L"\r\n";
        }
        if (theme.hue) changes += prefix + L"Hue=" + std::to_wstring(theme.hue) + L"\r\n";
        if (theme.brightness) changes += prefix + L"Brightness=" + std::to_wstring(theme.brightness) + L"\r\n";
        if (theme.contrast) changes += prefix + L"Contrast=" + std::to_wstring(theme.contrast) + L"\r\n";
    }
    if (paged) changes += L"View=Paged\r\n";
    if (plainPageBreaks) changes += L"PlainPageBreaks=On\r\n";
    if (preserveInlineTabs) changes += L"PreserveInlineTabs=On\r\n";
    if (!preserveNewlineTabs) changes += L"PreserveNewlineTabs=Off\r\n";
    if (softBreakSpace == SoftBreakSpace::zeroWidth) changes += L"SoftBreakSpace=ZeroWidth\r\n";
    else if (softBreakSpace == SoftBreakSpace::regular) changes += L"SoftBreakSpace=Regular\r\n";
    if (formattingSigns == CountVisibility::selection) changes += L"FormattingSigns=Selection\r\n";
    else if (formattingSigns == CountVisibility::always) changes += L"FormattingSigns=Always\r\n";
    if (!wrap) changes += L"Wrap=Off\r\n";
    if (wrapColumns) changes += L"WrapColumns=" + std::to_wstring(wrapColumns) + L"\r\n";
    if (wrapSnap == WrapSnap::always) changes += L"WrapSnap=Always\r\n";
    if (wrapSnap == WrapSnap::never) changes += L"WrapSnap=Never\r\n";
    if (wrapSnap == WrapSnap::pageWidth) changes += L"WrapSnap=PageWidth\r\n";
    if (wrapPadding != defaultWrapPadding) changes += L"WrapPadding=" + std::to_wstring(wrapPadding) + L"\r\n";
    if (wrapSnapOffset) changes += L"WrapSnapOffset=" + std::to_wstring(wrapSnapOffset) + L"\r\n";
    if (headerAnimation == HeaderAnimation::fade) changes += L"Header=Fade\r\n";
    if (headerAnimation == HeaderAnimation::slide) changes += L"Header=Slide\r\n";
    if (pin) changes += L"Pin=On\r\n";
    if (showHandles) changes += L"ShowHandles=Always\r\n";
    if (!hideHeader) changes += L"HideHeaderInCleanMode=Off\r\n";
    if (hideStatus) changes += L"HideStatusInCleanMode=On\r\n";
    if (!cleanOnMaximize) changes += L"CleanOnMaximize=Off\r\n";
    if (defaultClean) changes += L"DefaultCleanMode=On\r\n";
    if (zoom != 100) changes += L"Zoom=" + std::to_wstring(zoom) + L"\r\n";
    if (!minimumWindowedMargin) changes += L"MinimumWindowedMargin=Off\r\n";
    if (margin) changes += L"Margin=" + std::to_wstring(margin) + L"\r\n";
    if (pagePadding != 12) changes += L"PagePadding=" + std::to_wstring(pagePadding) + L"\r\n";
    if (fadeRadius != defaultFadeRadius) changes += L"InterfaceFadeRadius=" + std::to_wstring(fadeRadius) + L"\r\n";
    if (chromeDelayMs != 600) changes += L"ChromeHideDelayMs=" + std::to_wstring(chromeDelayMs) + L"\r\n";
    if (chromeFadeMs != 310) changes += L"ChromeFadeMs=" + std::to_wstring(chromeFadeMs) + L"\r\n";
    if (chromeOpacityPercent != 80) changes += L"ChromeOpacityPercent=" + std::to_wstring(chromeOpacityPercent) + L"\r\n";
    for (std::size_t i = 0; i < selectionKeys.size(); ++i) {
        if (selectionCounts[i] == defaultCounts[i]) continue;
        const auto value = selectionCounts[i] == CountVisibility::hidden ? L"Off" :
            selectionCounts[i] == CountVisibility::always ? L"Always" : L"Selection";
        changes += std::wstring(selectionKeys[i]) + L"=" + value + L"\r\n";
    }
    if (hierarchyScore == CountVisibility::hidden) changes += L"HierarchyScore=Off\r\n";
    else if (hierarchyScore == CountVisibility::always) changes += L"HierarchyScore=Always\r\n";
    if (toolbar.position == ToolbarPosition::workspaceEdge) changes += L"ToolbarPosition=WorkspaceEdge\r\n";
    if (toolbar.offset) changes += L"ToolbarOffset=" + std::to_wstring(toolbar.offset) + L"\r\n";
    if (!toolbar.outlined) changes += L"ToolPanelOutlines=Off\r\n";
    if (toolbar.order != ToolbarSettings{}.order) {
        changes += L"ToolbarOrder=";
        for (const auto tool : toolbar.order) {
            if (tool != toolbar.order.front()) changes += L',';
            changes += toolKeys[index(tool)];
        }
        changes += L"\r\n";
    }
    std::wstring hiddenTools;
    for (std::size_t n = 0; n < toolCount; ++n) {
        if (toolbar.visible[n]) continue;
        if (!hiddenTools.empty()) hiddenTools += L',';
        hiddenTools += toolKeys[n];
    }
    if (!hiddenTools.empty()) changes += L"HiddenTools=" + hiddenTools + L"\r\n";
    if (!workflow.combinePartial) changes += L"CombinePartialParagraphs=Off\r\n";
    if (!workflow.mergeHyphenatedBreaks) changes += L"MergeHyphenatedBreaks=Off\r\n";
    if (!workflow.selectParentOnDoubleClick) changes += L"SelectParentOnDoubleClick=Off\r\n";
    if (!workflow.smartMerge) changes += L"SmartInlineMerger=Off\r\n";
    if (!workflow.hiddenBlock) changes += L"HiddenSectionBlock=Off\r\n";
    if (workflow.hiddenInfo) changes += L"HiddenSectionInfo=On\r\n";
    if (workflow.changedParagraphs) changes += L"EditedParagraphs=On\r\n";
    const Settings defaults;
    if (workflow.dragCollapsePercent != defaults.workflow.dragCollapsePercent)
        changes += L"DragCollapsePercent=" + std::to_wstring(workflow.dragCollapsePercent) + L"\r\n";
    std::wostringstream analysisLines;
    if (analysisPreset != defaults.analysisPreset)
        analysisLines << L"AnalysisPreset=" << std::quoted(analysisPreset) << L"\r\n";
    if (analysis != defaults.analysis) {
        analysisLines << L"StructureAnalysis=";
        writeAnalysisRules(analysisLines, analysis);
        analysisLines << L"\r\n";
    }
    if (analysisPresets != defaults.analysisPresets) {
        analysisLines << L"AnalysisPresetList=3\r\n";
        for (const auto& preset : std::span(analysisPresets).subspan(1)) {
            analysisLines << L"AnalysisPresetEntry=" << std::quoted(preset.name) << L' ';
            writeAnalysisRules(analysisLines, preset.rules);
            analysisLines << L"\r\n";
        }
    }
    changes += analysisLines.str();
    const auto busyValue = [&](const wchar_t* name, int current, int fallback) {
        if (current != fallback) changes += std::wstring(name) + L"=" + std::to_wstring(current) + L"\r\n";
    };
    busyValue(L"BusyCursorSize", busyCursor.size, defaults.busyCursor.size);
    busyValue(L"BusyCursorPeriodMs", busyCursor.periodMs, defaults.busyCursor.periodMs);
    busyValue(L"BusyCursorX", busyCursor.x, defaults.busyCursor.x);
    busyValue(L"BusyCursorY", busyCursor.y, defaults.busyCursor.y);
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if (keys[i] != defaults.keys[i]) changes += std::wstring(commands[i].name) + L"=" + chordName(keys[i]) + L"\r\n";
    }
    if (changes.empty()) return DeleteFileW(path.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND;
    replaceBytes(path, toUtf8(L"[CleanSlate]\r\n" + changes));
    return true;
}

std::filesystem::path programPath() {
    std::wstring buffer(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length == buffer.size()) systemError("Could not locate CleanSlate");
    buffer.resize(length);
    return buffer;
}

std::optional<std::filesystem::path> fileDialog(HWND owner, bool save, const std::filesystem::path& suggested, bool pdf) {
    wchar_t buffer[32768]{};
    const auto name = suggested.wstring();
    std::copy_n(name.begin(), std::min(name.size(), std::size(buffer) - 1), buffer);
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = pdf ? L"PDF documents\0*.pdf\0All files\0*.*\0"
                            : L"Text documents\0*.txt\0All files\0*.*\0";
    dialog.lpstrFile = buffer;
    dialog.nMaxFile = static_cast<DWORD>(std::size(buffer));
    dialog.lpstrDefExt = pdf ? L"pdf" : L"txt";
    dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if (save ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog)) return std::filesystem::path(buffer);
    if (CommDlgExtendedError()) throw std::runtime_error("The file dialog could not complete.");
    return std::nullopt;
}

std::wstring lineEndings(std::wstring_view text, Newline newline) {
    if (newline == Newline::lf) return std::wstring(text);
    std::wstring result;
    result.reserve(text.size());
    for (const auto ch : text) {
        if (ch != L'\n') result += ch;
        else result += newline == Newline::crlf ? L"\r\n" : L"\r";
    }
    return result;
}

LoadedFile readFile(const std::filesystem::path& path, const Progress& progress) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto length = input.tellg();
    if (length < 0) throw std::runtime_error("Could not read the file.");
    if (length > INT_MAX) throw std::runtime_error("File is too large.");
    std::string bytes(static_cast<std::size_t>(length), '\0');
    input.seekg(0);
    for (std::size_t done = 0; done < bytes.size();) {
        const auto chunk = std::min<std::size_t>(bytes.size() - done, 1u << 20);
        if (!input.read(bytes.data() + done, static_cast<std::streamsize>(chunk)))
            throw std::runtime_error("Could not finish reading the file.");
        done += chunk;
        if (progress) progress(static_cast<int>(850.0 * done / bytes.size()));
    }
    const std::string_view contents(bytes);
    LoadedFile result;
    if (contents.starts_with(std::string_view("\xff\xfe\0\0", 4)) || contents.starts_with(std::string_view("\0\0\xfe\xff", 4))) {
        throw std::runtime_error("Convert this UTF-32 file to UTF-8 before opening it.");
    }
    if (contents.starts_with("\xff\xfe") || contents.starts_with("\xfe\xff")) {
        const bool littleEndian = contents.starts_with("\xff\xfe");
        result.format.encoding = littleEndian ? Encoding::utf16LE : Encoding::utf16BE;
        result.format.bom = true;
        if (bytes.size() % 2 != 0) throw std::runtime_error("The UTF-16 file has an incomplete code unit.");
        for (std::size_t i = 2; i < bytes.size(); i += 2) {
            const auto a = static_cast<unsigned char>(bytes[i]);
            const auto b = static_cast<unsigned char>(bytes[i + 1]);
            result.text += static_cast<wchar_t>(littleEndian ? a | (b << 8) : (a << 8) | b);
        }
        checkUtf16(result.text);
    } else {
        result.format.bom = contents.starts_with("\xef\xbb\xbf");
        result.text = fromUtf8(contents.substr(result.format.bom ? 3 : 0));
    }
    if (result.text.find(L'\0') != std::wstring::npos) throw std::runtime_error("The file contains null characters.");
    const auto firstBreak = result.text.find_first_of(L"\r\n");
    if (firstBreak != std::wstring::npos) {
        if (result.text[firstBreak] == L'\n') result.format.newline = Newline::lf;
        else if (firstBreak + 1 == result.text.size() || result.text[firstBreak + 1] != L'\n') result.format.newline = Newline::cr;
    }
    result.text = normalize(result.text);
    if (progress) progress(950);
    return result;
}

void writeFile(const std::filesystem::path& path, std::wstring_view text, TextFormat format, const Progress& progress) {
    const auto value = lineEndings(text, format.newline);
    std::string bytes;
    if (format.encoding == Encoding::utf8) {
        if (format.bom) bytes = "\xef\xbb\xbf";
        bytes += toUtf8(value);
    } else {
        checkUtf16(value);
        const bool littleEndian = format.encoding == Encoding::utf16LE;
        bytes = littleEndian ? "\xff\xfe" : "\xfe\xff";
        bytes.reserve(2 + value.size() * 2);
        for (const unsigned unit : value) {
            const auto lowerByte = static_cast<char>(unit & 0xff);
            const auto upperByte = static_cast<char>(unit >> 8);
            bytes += littleEndian ? lowerByte : upperByte;
            bytes += littleEndian ? upperByte : lowerByte;
        }
    }
    if (progress) progress(150);
    replaceBytes(path, bytes, progress);
}

std::wstring formatLabel(TextFormat format) {
    std::wstring label = format.encoding == Encoding::utf16LE ? L"UTF-16 LE" :
        format.encoding == Encoding::utf16BE ? L"UTF-16 BE" : format.bom ? L"UTF-8 BOM" : L"UTF-8";
    label += format.newline == Newline::crlf ? L"  ·  CRLF" : format.newline == Newline::lf ? L"  ·  LF" : L"  ·  CR";
    return label;
}

void showError(HWND owner, std::wstring_view title, const std::exception& error) {
    const std::string message(error.what());
    std::wstring detail;
    try {
        detail = fromUtf8(message);
    } catch (...) {
        detail.assign(message.begin(), message.end());
    }
    MessageBoxW(owner, detail.c_str(), std::wstring(title).c_str(), MB_OK | MB_ICONERROR);
}

HFONT editorFont(int height) {
    return CreateFontW(-height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, editorFamily());
}

bool drawTextRow(HDC dc, std::wstring_view row, std::span<const int> positions, int x, int y) {
    std::vector<int> advances(row.size());
    for (Offset i = 0; i < row.size(); ++i) advances[i] = positions[i + 1] - positions[i];
    for (Offset start = 0; start < row.size();) {
        const auto end = std::min(row.find_first_of(L"\t\u200b", start), row.size());
        if (end > start) {
            if (!ExtTextOutW(dc, x + positions[start], y, 0, nullptr, row.data() + start,
                static_cast<UINT>(end - start), advances.data() + start)) return false;
        }
        start = end + 1;
    }
    return true;
}

} // namespace slate
