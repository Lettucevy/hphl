#include "textedit/TextEditor.h"
#include <string>
#include <cstdint>

static const TextEditor::LanguageDefinition& HPHL_LanguageDefinition() {
    static bool inited = false;
    static TextEditor::LanguageDefinition langDef;
    if (!inited) {
        static const char* const keywords[] = {
            "module", "import", "class", "struct", "interface", "fn", "void",
            "int", "int8", "int16", "int32", "int64", "uint", "uint8", "uint16", "uint32", "uint64",
            "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64",
            "float", "float32", "float64", "f32", "f64", "double", "bool", "byte", "char", "string", "ptr",
            "float4", "float8", "double2", "double4", "int4", "simd", "span", "slice", "tensor", "channel", "task",
            "atomic", "threadlocal", "shared", "scratch", "spawn", "parallel", "foreach", "await", "async", "lock", "defer",
            "mutex", "semaphore", "barrier", "event",
            "wrap", "saturate", "checked", "fast", "ieee", "soa", "layout",
            "return", "if", "else", "while", "for", "in", "switch", "case", "default", "break", "continue", "match", "when",
            "try", "catch", "throw", "assert", "panic",
            "new", "null", "true", "false", "extern", "public", "private", "protected",
            "static", "this", "super", "const", "let", "var",
            "in", "out", "ref", "comptime", "abstract", "virtual", "override", "final"
        };
        for (auto& k : keywords)
            langDef.mKeywords.insert(k);

        static const char* const identifiers[] = {
            "print", "println", "toString", "mem_alloc", "mem_free", "mem_copy", "mem_zero",
            "mem_peek_u8", "mem_poke_u8", "mem_peek_i32", "mem_poke_i32", "mem_peek_u32", "mem_poke_u32",
            "mem_peek_i64", "mem_poke_i64", "mem_peek_f32", "mem_poke_f32", "mem_peek_f64", "mem_poke_f64",
            "mem_peek_ptr", "mem_poke_ptr", "mem_peek_str",
            "file_exists", "read_file", "write_file", "remove_file",
            "list_dir", "read_lines", "str_len", "sub_str", "index_of", "last_index_of",
            "starts_with", "ends_with", "replace", "split", "trim", "up_case", "down_case",
            "parse_int", "parse_double", "now_ms", "clock_ns", "ord", "chr", "contains",
            "SystemRun", "task_spawn", "task_join", "channel_create", "channel_send", "channel_recv",
            "Window", "InputState", "ImGui", "Path"
        };
        for (auto& k : identifiers) {
            TextEditor::Identifier id;
            id.mDeclaration = "Símbolo Builtin / Padrão HP-HL v2";
            langDef.mIdentifiers.insert(std::make_pair(std::string(k), id));
        }

        langDef.mTokenRegexStrings.push_back(std::make_pair("[ \\t]*#[ \\t]*[a-zA-Z_]+", TextEditor::PaletteIndex::Preprocessor));
        langDef.mTokenRegexStrings.push_back(std::make_pair("L?\\\"(\\\\.|[^\\\"])*\\\"", TextEditor::PaletteIndex::String));
        langDef.mTokenRegexStrings.push_back(std::make_pair("\\'\\\\?[^\\']\\'", TextEditor::PaletteIndex::CharLiteral));
        langDef.mTokenRegexStrings.push_back(std::make_pair("[+-]?([0-9]+([.][0-9]*)?|[.][0-9]+)([eE][+-]?[0-9]+)?[fF]?", TextEditor::PaletteIndex::Number));
        langDef.mTokenRegexStrings.push_back(std::make_pair("[+-]?[0-9]+[Uu]?[lL]?[lL]?", TextEditor::PaletteIndex::Number));
        langDef.mTokenRegexStrings.push_back(std::make_pair("0[xX][0-9a-fA-F]+[uU]?[lL]?[lL]?", TextEditor::PaletteIndex::Number));
        langDef.mTokenRegexStrings.push_back(std::make_pair("[a-zA-Z_][a-zA-Z0-9_]*", TextEditor::PaletteIndex::Identifier));
        langDef.mTokenRegexStrings.push_back(std::make_pair("[\\[\\]\\{\\}\\!\\%\\^\\&\\*\\(\\)\\-\\+\\=\\~\\|\\<\\>\\?\\/\\;\\,\\.]", TextEditor::PaletteIndex::Punctuation));

        langDef.mCommentStart = "/*";
        langDef.mCommentEnd = "*/";
        langDef.mSingleLineComment = "//";
        langDef.mCaseSensitive = true;
        langDef.mAutoIndentation = true;
        langDef.mName = "HP-HL";
        inited = true;
    }
    return langDef;
}

#ifdef __cplusplus
extern "C" {
#endif

__declspec(dllexport) void* TextEditor_Create() {
    TextEditor* te = new TextEditor();
    te->SetLanguageDefinition(HPHL_LanguageDefinition());
    te->SetShowWhitespaces(false);
    return te;
}

__declspec(dllexport) void TextEditor_SetShowWhitespaces(void* handle, bool show) {
    if (!handle) return;
    static_cast<TextEditor*>(handle)->SetShowWhitespaces(show);
}

__declspec(dllexport) void TextEditor_SetFontScale(void* handle, double scale) {
    if (!handle) return;
    static_cast<TextEditor*>(handle)->SetFontScale((float)scale);
}

__declspec(dllexport) void TextEditor_InsertText(void* handle, const char* text) {
    if (!handle || !text) return;
    static_cast<TextEditor*>(handle)->InsertText(text);
}

__declspec(dllexport) void TextEditor_Destroy(void* handle) {
    if (handle) {
        delete static_cast<TextEditor*>(handle);
    }
}

__declspec(dllexport) void TextEditor_SetLanguage(void* handle, int lang) {
    if (!handle) return;
    TextEditor* te = static_cast<TextEditor*>(handle);
    switch (lang) {
        case 1: te->SetLanguageDefinition(TextEditor::LanguageDefinition::CPlusPlus()); break;
        case 2: te->SetLanguageDefinition(TextEditor::LanguageDefinition::C()); break;
        case 3: te->SetLanguageDefinition(TextEditor::LanguageDefinition::GLSL()); break;
        case 4: te->SetLanguageDefinition(TextEditor::LanguageDefinition::HLSL()); break;
        case 5: te->SetLanguageDefinition(TextEditor::LanguageDefinition::SQL()); break;
        case 6: te->SetLanguageDefinition(TextEditor::LanguageDefinition::Lua()); break;
        default: te->SetLanguageDefinition(TextEditor::LanguageDefinition::CPlusPlus()); break;
    }
}

__declspec(dllexport) void TextEditor_SetText(void* handle, const char* text) {
    if (!handle || !text) return;
    static_cast<TextEditor*>(handle)->SetText(text);
}

__declspec(dllexport) void TextEditor_ClearTextChanged(void* handle) {
    if (!handle) return;
    static_cast<TextEditor*>(handle)->ClearTextChanged();
}

static std::string g_textBuffer;

__declspec(dllexport) const char* TextEditor_GetText(void* handle) {
    if (!handle) return "";
    g_textBuffer = static_cast<TextEditor*>(handle)->GetText();
    return g_textBuffer.c_str();
}

__declspec(dllexport) void TextEditor_Render(void* handle, const char* title, double w, double h, bool border) {
    if (!handle || !title) return;
    static_cast<TextEditor*>(handle)->Render(title, ImVec2((float)w, (float)h), border);
}

__declspec(dllexport) int64_t TextEditor_GetTotalLines(void* handle) {
    if (!handle) return 0;
    return static_cast<TextEditor*>(handle)->GetTotalLines();
}

__declspec(dllexport) void TextEditor_GetCursorPosition(void* handle, int* out_line, int* out_col) {
    if (!handle) return;
    auto coord = static_cast<TextEditor*>(handle)->GetCursorPosition();
    if (out_line) *out_line = coord.mLine;
    if (out_col) *out_col = coord.mColumn;
}

__declspec(dllexport) void TextEditor_SetCursorPosition(void* handle, int line, int col) {
    if (!handle) return;
    static_cast<TextEditor*>(handle)->SetCursorPosition(TextEditor::Coordinates(line, col));
}

__declspec(dllexport) bool TextEditor_IsTextChanged(void* handle) {
    if (!handle) return false;
    return static_cast<TextEditor*>(handle)->IsTextChanged();
}

__declspec(dllexport) bool TextEditor_CanUndo(void* handle) {
    if (!handle) return false;
    return static_cast<TextEditor*>(handle)->CanUndo();
}

__declspec(dllexport) bool TextEditor_CanRedo(void* handle) {
    if (!handle) return false;
    return static_cast<TextEditor*>(handle)->CanRedo();
}

__declspec(dllexport) void TextEditor_Undo(void* handle) {
    if (!handle) return;
    static_cast<TextEditor*>(handle)->Undo();
}

__declspec(dllexport) void TextEditor_Redo(void* handle) {
    if (!handle) return;
    static_cast<TextEditor*>(handle)->Redo();
}

__declspec(dllexport) void TextEditor_Copy(void* handle) {
    if (!handle) return;
    static_cast<TextEditor*>(handle)->Copy();
}

__declspec(dllexport) void TextEditor_Cut(void* handle) {
    if (!handle) return;
    static_cast<TextEditor*>(handle)->Cut();
}

__declspec(dllexport) void TextEditor_Paste(void* handle) {
    if (!handle) return;
    static_cast<TextEditor*>(handle)->Paste();
}

__declspec(dllexport) void TextEditor_SelectAll(void* handle) {
    if (!handle) return;
    static_cast<TextEditor*>(handle)->SelectAll();
}

__declspec(dllexport) bool TextEditor_HasSelection(void* handle) {
    if (!handle) return false;
    return static_cast<TextEditor*>(handle)->HasSelection();
}

__declspec(dllexport) void TextEditor_SetReadOnly(void* handle, bool readOnly) {
    if (!handle) return;
    static_cast<TextEditor*>(handle)->SetReadOnly(readOnly);
}

__declspec(dllexport) int64_t TextEditor_GetCursorLine(void* handle) {
    if (!handle) return 0;
    return static_cast<TextEditor*>(handle)->GetCursorPosition().mLine;
}

__declspec(dllexport) int64_t TextEditor_GetCursorColumn(void* handle) {
    if (!handle) return 0;
    return static_cast<TextEditor*>(handle)->GetCursorPosition().mColumn;
}

__declspec(dllexport) void TextEditor_ClearErrorMarkers(void* handle) {
    if (!handle) return;
    static_cast<TextEditor*>(handle)->SetErrorMarkers(TextEditor::ErrorMarkers());
}

__declspec(dllexport) void TextEditor_AddErrorMarker(void* handle, int line, const char* msg) {
    if (!handle) return;
    TextEditor* te = static_cast<TextEditor*>(handle);
    auto markers = te->GetErrorMarkers();
    markers[line] = msg ? msg : "Erro";
    te->SetErrorMarkers(markers);
}

__declspec(dllexport) void TextEditor_ToggleBreakpoint(void* handle, int line) {
    if (!handle) return;
    TextEditor* te = static_cast<TextEditor*>(handle);
    auto bps = te->GetBreakpoints();
    if (bps.count(line)) bps.erase(line);
    else bps.insert(line);
    te->SetBreakpoints(bps);
}

static std::string g_selectedTextBuffer;
__declspec(dllexport) const char* TextEditor_GetSelectedText(void* handle) {
    if (!handle) return "";
    g_selectedTextBuffer = static_cast<TextEditor*>(handle)->GetSelectedText();
    return g_selectedTextBuffer.c_str();
}

__declspec(dllexport) void TextEditor_SetSelection(void* handle, int startLine, int startCol, int endLine, int endCol) {
    if (!handle) return;
    TextEditor* te = static_cast<TextEditor*>(handle);
    te->SetSelection(TextEditor::Coordinates(startLine, startCol), TextEditor::Coordinates(endLine, endCol));
    te->SetCursorPosition(TextEditor::Coordinates(endLine, endCol));
}

extern int g_TextEditorContextAction;
__declspec(dllexport) int64_t TextEditor_GetContextAction(void* handle) {
    int act = g_TextEditorContextAction;
    g_TextEditorContextAction = 0;
    return act;
}

__declspec(dllexport) double TextEditor_GetCursorScreenPosX(void* handle) {
    if (!handle) return 0.0;
    return (double)static_cast<TextEditor*>(handle)->GetLastCursorScreenPos().x;
}

__declspec(dllexport) double TextEditor_GetCursorScreenPosY(void* handle) {
    if (!handle) return 0.0;
    return (double)static_cast<TextEditor*>(handle)->GetLastCursorScreenPos().y;
}

extern bool g_AutoCompleteActive;
extern int g_AutoCompleteNavAction;

__declspec(dllexport) void TextEditor_SetAutoCompleteActive(bool active) {
    g_AutoCompleteActive = active;
}

__declspec(dllexport) int64_t TextEditor_GetAutoCompleteNavAction() {
    int act = g_AutoCompleteNavAction;
    g_AutoCompleteNavAction = 0;
    return act;
}

// ==== Multi-cursor ====
__declspec(dllexport) void TextEditor_AddCaret(void* handle, int line, int col) {
    if (!handle) return;
    static_cast<TextEditor*>(handle)->AddCaret(TextEditor::Coordinates(line, col));
}
__declspec(dllexport) void TextEditor_ClearExtraCarets(void* handle) {
    if (!handle) return;
    static_cast<TextEditor*>(handle)->ClearExtraCarets();
}
__declspec(dllexport) int64_t TextEditor_GetExtraCaretCount(void* handle) {
    if (!handle) return 0;
    return (int64_t)static_cast<TextEditor*>(handle)->GetExtraCaretCount();
}
__declspec(dllexport) void TextEditor_GetExtraCaret(void* handle, int index, int* out_line, int* out_col) {
    if (!handle || !out_line || !out_col) return;
    auto c = static_cast<TextEditor*>(handle)->GetExtraCaret(index);
    if (c.mLine < 0) { *out_line = 0; *out_col = 0; return; }
    *out_line = c.mLine;
    *out_col = c.mColumn;
}
__declspec(dllexport) void TextEditor_RemoveLastExtraCaret(void* handle) {
    if (!handle) return;
    static_cast<TextEditor*>(handle)->RemoveLastExtraCaret();
}

__declspec(dllexport) bool TextEditor_IsBoxSelecting(void* handle) {
    if (!handle) return false;
    return static_cast<TextEditor*>(handle)->IsBoxSelecting();
}

__declspec(dllexport) void TextEditor_GetBoxBounds(void* handle, int* out_anchorLine, int* out_anchorCol, int* out_endLine, int* out_endCol) {
    if (!handle || !out_anchorLine || !out_anchorCol || !out_endLine || !out_endCol) return;
    TextEditor* te = static_cast<TextEditor*>(handle);
    auto a = te->GetBoxAnchor();
    auto e = te->GetBoxEnd();
    *out_anchorLine = a.mLine;
    *out_anchorCol = a.mColumn;
    *out_endLine = e.mLine;
    *out_endCol = e.mColumn;
}

// ==== Rename (Ctrl+R) ====
static std::string g_renameTargetBuffer;

__declspec(dllexport) const char* TextEditor_GetRenameTarget(void* handle) {
    if (!handle) return "";
    g_renameTargetBuffer = static_cast<TextEditor*>(handle)->GetRenameTarget();
    return g_renameTargetBuffer.c_str();
}

__declspec(dllexport) int64_t TextEditor_RenameSymbol(void* handle, const char* oldName, const char* newName) {
    if (!handle || !oldName || !newName) return 0;
    return (int64_t)static_cast<TextEditor*>(handle)->RenameSymbol(oldName, newName);
}

#ifdef __cplusplus
}
#endif
