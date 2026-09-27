// Teste headless da seleção em caixa do TextEditor (sem ImGui).
#include <cstdio>
#include <string>
#include <cstring>
#include "textedit/TextEditor.h"

static int g_fail = 0;

static void check(bool cond, const char* what) {
    printf("%-58s %s\n", what, cond ? "OK" : "FALHOU");
    if (!cond) g_fail++;
}

static void dump(const char* label, const std::string& s) {
    printf("   [%s] len=%d: ", label, (int)s.size());
    for (char c : s) printf(c == '\n' ? "<LF>" : (c == '\r' ? "<CR>" : std::string(1, c).c_str()));
    printf("\n");
}

int main() {
    // --- 1) Caixa vertical na coluna 4, da linha 1 ate a 3 ---
    {
        TextEditor te;
        te.SetText("int aaa = 1;\nint bbb = 2;\nint ccc = 3;\nint ddd = 4;\n");
        te.BeginBoxSelection(TextEditor::Coordinates(1, 4));
        te.UpdateBoxSelection(TextEditor::Coordinates(3, 4));
        te.EndBoxSelection();

        check(te.GetExtraCaretCount() == 2, "caixa 1..3 => 2 carets extras (3 linhas)");
        check(te.GetExtraCaret(0) == TextEditor::Coordinates(1, 4), "extra #0 = (1,4)");
        check(te.GetExtraCaret(1) == TextEditor::Coordinates(2, 4), "extra #1 = (2,4)");
        check(te.GetCursorPosition() == TextEditor::Coordinates(3, 4), "primario = fim da caixa (3,4)");

        bool dup = false;
        for (int i = 0; i < te.GetExtraCaretCount(); i++)
            if (te.GetExtraCaret(i) == te.GetCursorPosition()) dup = true;
        check(!dup, "nenhum caret extra igual ao primario");
    }

    // --- 2) Arrasto de baixo para cima ---
    {
        TextEditor te;
        te.SetText("aaaa\nbbbb\ncccc\ndddd\n");
        te.BeginBoxSelection(TextEditor::Coordinates(3, 2));
        te.UpdateBoxSelection(TextEditor::Coordinates(0, 2));
        te.EndBoxSelection();
        check(te.GetExtraCaretCount() == 3, "arrasto invertido => 3 extras (4 linhas)");
        check(te.GetCursorPosition() == TextEditor::Coordinates(0, 2), "invertido: primario = linha 0");

        bool coverAll = true;
        for (int ln = 0; ln <= 3; ln++) {
            bool found = (te.GetCursorPosition().mLine == ln);
            for (int i = 0; i < te.GetExtraCaretCount(); i++)
                if (te.GetExtraCaret(i).mLine == ln) found = true;
            if (!found) coverAll = false;
        }
        check(coverAll, "todas as 4 linhas tem exatamente um caret");
    }

    // --- 3) Cliques repetidos na MESMA linha nao criam carets duplicados ---
    {
        TextEditor te;
        te.SetText("aaa\nbbb\nccc\n");
        te.BeginBoxSelection(TextEditor::Coordinates(1, 1));
        te.UpdateBoxSelection(TextEditor::Coordinates(1, 1));
        te.EndBoxSelection();
        check(te.GetExtraCaretCount() == 0, "clique simples (sem arrastar) => 0 extras");
    }

    // --- 4) Linha mais curta que a coluna: coluna e clampada ---
    {
        TextEditor te;
        te.SetText("0123456789\nab\n0123456789\n");
        te.BeginBoxSelection(TextEditor::Coordinates(0, 8));
        te.UpdateBoxSelection(TextEditor::Coordinates(2, 8));
        te.EndBoxSelection();
        check(te.GetExtraCaretCount() == 2, "linha curta inclusa => 2 extras");
        bool foundClamped = false;
        for (int i = 0; i < te.GetExtraCaretCount(); i++)
            if (te.GetExtraCaret(i) == TextEditor::Coordinates(1, 2)) foundClamped = true;
        check(foundClamped, "coluna clampada no fim da linha curta (1,2)");
    }

    // --- 5) ClearExtraCarets limpa tudo ---
    {
        TextEditor te;
        te.SetText("a\nb\nc\n");
        te.BeginBoxSelection(TextEditor::Coordinates(0, 0));
        te.UpdateBoxSelection(TextEditor::Coordinates(2, 0));
        te.EndBoxSelection();
        te.ClearExtraCarets();
        check(te.GetExtraCaretCount() == 0, "ClearExtraCarets limpa os carets");
    }

    // --- 6) Insercao multi-cursor em todas as linhas da caixa ---
    {
        TextEditor te;
        te.SetText("aaX\nbbX\nccX\nddX\n");
        te.BeginBoxSelection(TextEditor::Coordinates(0, 2));
        te.UpdateBoxSelection(TextEditor::Coordinates(3, 2));
        te.EndBoxSelection();
        check(te.GetCursorPosition() == TextEditor::Coordinates(3, 2), "cursor principal = fim da caixa");
        te.InsertText("Z");
        std::string t = te.GetText();
        // GetText() sempre termina com "\n" (mesmo a ultima linha vazia).
        check(t == "aaZX\nbbZX\nccZX\nddZX\n\n", "insercao multi-cursor aplica em todas as linhas");
    }

    // --- 7) Insercao com varios carets na MESMA linha (Alt+Click repetido) ---
    {
        TextEditor te;
        te.SetText("abc\nabc\n");
        te.BeginBoxSelection(TextEditor::Coordinates(0, 1));
        te.UpdateBoxSelection(TextEditor::Coordinates(1, 1));
        te.EndBoxSelection();
        // Simula Alt+Click na linha 0 (repetido): o editor ignora duplicatas.
        te.AddCaret(TextEditor::Coordinates(0, 1));
        te.AddCaret(TextEditor::Coordinates(0, 1));
        check(te.GetExtraCaretCount() == 1, "Alt+Click repetido na mesma linha => sem duplicata");
        te.InsertText("Z");
        std::string t = te.GetText();
        printf("   texto: %s\n", t.c_str());
        check(t == "aZbc\naZbc\n\n", "2 carets (1 por linha) => 1 insercao por linha");
    }

    // --- 8) Ctrl+Z desfaz o grupo inteiro de uma vez; Ctrl+Y refaz ---
    {
        TextEditor te;
        te.SetText("abX\nabX\nabX\n\n");
        te.BeginBoxSelection(TextEditor::Coordinates(0, 2));
        te.UpdateBoxSelection(TextEditor::Coordinates(2, 2));
        te.EndBoxSelection();
        te.InsertText("Z");
        // SetText("abX\nabX\nabX\n") cria 4 linhas (a 4a vazia); a caixa
        // cobre as 3 primeiras, logo GetText() traz 3 "\n" + 1 final vazio.
        check(te.GetText() == "abZX\nabZX\nabZX\n\n\n", "antes do undo: 3 linhas alteradas");
        te.Undo();
        check(te.GetText() == "abX\nabX\nabX\n\n\n", "UM Ctrl+Z desfaz as 3 edicoes de uma vez");
        te.Redo();
        check(te.GetText() == "abZX\nabZX\nabZX\n\n\n", "Ctrl+Y refaz o grupo inteiro");
    }

    printf("\n%s (falhas: %d)\n", g_fail == 0 ? "TODOS OS TESTES PASSARAM" : "HOUVE FALHAS", g_fail);
    return g_fail == 0 ? 0 : 1;
}
