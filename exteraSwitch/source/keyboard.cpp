#include "keyboard.hpp"
#include "gfx_cache.hpp"
#include <algorithm>
#include <cstring>
#include <vector>

namespace {
void popLastUtf8(std::string& s) {
    if (s.empty()) return;
    while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) {
        s.pop_back();
    }
    if (!s.empty()) s.pop_back();
}

void drawKbdText(SDL_Renderer* r, TTF_Font* font, const std::string& text, int x, int y, SDL_Color color) {
    if (!font || text.empty()) return;
    SDL_Surface* surf = TTF_RenderUTF8_Blended(font, text.c_str(), color);
    if (!surf) return;
    SDL_Texture* tex = SDL_CreateTextureFromSurface(r, surf);
    if (tex) {
        SDL_Rect dst{x, y, surf->w, surf->h};
        SDL_RenderCopy(r, tex, nullptr, &dst);
        SDL_DestroyTexture(tex);
    }
    SDL_FreeSurface(surf);
}
} // namespace

bool showSystemKeyboard(const char* guideText, const char* initialText, std::string& outText, int maxLen) {
    SwkbdConfig kbd;
    Result rc = swkbdCreate(&kbd, 0);
    if (R_FAILED(rc)) return false;

    swkbdConfigMakePresetDefault(&kbd);
    swkbdConfigSetType(&kbd, SwkbdType_All);
    swkbdConfigSetGuideText(&kbd, guideText);
    if (initialText && initialText[0] != '\0') {
        swkbdConfigSetInitialText(&kbd, initialText);
    }
    swkbdConfigSetStringLenMax(&kbd, maxLen);

    char buf[512] = {0};
    rc = swkbdShow(&kbd, buf, sizeof(buf));
    swkbdClose(&kbd);

    if (R_SUCCEEDED(rc)) {
        outText = buf;
        return true;
    }
    return false;
}

bool showExteraKeyboard(SDL_Renderer* r, TTF_Font* fontTitle, TTF_Font* fontRegular, TTF_Font* fontSmall,
                        const ThemePalette& pal, PadState* pad, const char* guide,
                        const std::string& initialText, std::string& outText, bool startRussian) {
    static const char* kRowsRuLower[4][12] = {
        {"1","2","3","4","5","6","7","8","9","0","-","="},
        {"й","ц","у","к","е","н","г","ш","щ","з","х","ъ"},
        {"ф","ы","в","а","п","р","о","л","д","ж","э","ё"},
        {"я","ч","с","м","и","т","ь","б","ю",".",",","!"}
    };
    static const char* kRowsRuUpper[4][12] = {
        {"!","\"","№",";","%",":","?","*","(",")","_","+"},
        {"Й","Ц","У","К","Е","Н","Г","Ш","Щ","З","Х","Ъ"},
        {"Ф","Ы","В","А","П","Р","О","Л","Д","Ж","Э","Ё"},
        {"Я","Ч","С","М","И","Т","Ь","Б","Ю","/","@","#"}
    };
    static const char* kRowsEnLower[4][12] = {
        {"1","2","3","4","5","6","7","8","9","0","-","="},
        {"q","w","e","r","t","y","u","i","o","p","[","]"},
        {"a","s","d","f","g","h","j","k","l",";","'","/"},
        {"z","x","c","v","b","n","m",",",".","?","!","@"}
    };
    static const char* kRowsEnUpper[4][12] = {
        {"!","@","#","$","%","^","&","*","(",")","_","+"},
        {"Q","W","E","R","T","Y","U","I","O","P","{","}"},
        {"A","S","D","F","G","H","J","K","L",":","\"","\\"},
        {"Z","X","C","V","B","N","M","<",">","/","~","_"}
    };
    const char* actionLabels[6] = {"Shift", "RU/EN", "Space", "Bksp", "SysKbd", "Send / OK"};

    std::string text = initialText;
    bool isRu = startRussian;
    bool shift = false;
    int curRow = 1;
    int curCol = 0;

    constexpr int kBoxX = 110, kBoxY = 120, kBoxW = 1060, kBoxH = 520;

    while (appletMainLoop()) {
        padUpdate(pad);
        u64 kDown = padGetButtonsDown(pad);

        if (kDown & HidNpadButton_Minus) return false;
        if (kDown & HidNpadButton_Plus) { outText = text; return true; }
        if (kDown & HidNpadButton_Y) isRu = !isRu;
        if (kDown & HidNpadButton_L) shift = !shift;
        if (kDown & HidNpadButton_X) text.push_back(' ');
        if (kDown & HidNpadButton_B) popLastUtf8(text);
        if (kDown & HidNpadButton_ZL) {
            std::string sysOut;
            if (showSystemKeyboard(guide, text.c_str(), sysOut, 256)) {
                outText = sysOut;
                return true;
            }
        }

        int colsInRow = (curRow == 4) ? 6 : 12;
        if (kDown & HidNpadButton_Left)  curCol = (curCol - 1 + colsInRow) % colsInRow;
        if (kDown & HidNpadButton_Right) curCol = (curCol + 1) % colsInRow;
        if (kDown & HidNpadButton_Up)    { curRow = (curRow + 4) % 5; int nc = (curRow == 4) ? 6 : 12; if (curCol >= nc) curCol = nc - 1; }
        if (kDown & HidNpadButton_Down)  { curRow = (curRow + 1) % 5; int nc = (curRow == 4) ? 6 : 12; if (curCol >= nc) curCol = nc - 1; }

        auto triggerKey = [&](int row, int col) -> int {
            if (row < 4) {
                const char* ch = isRu ? (shift ? kRowsRuUpper[row][col] : kRowsRuLower[row][col])
                                      : (shift ? kRowsEnUpper[row][col] : kRowsEnLower[row][col]);
                text += ch;
                if (shift && row > 0) shift = false;
                return 0;
            }
            switch (col) {
                case 0: shift = !shift; return 0;
                case 1: isRu = !isRu; return 0;
                case 2: text.push_back(' '); return 0;
                case 3: popLastUtf8(text); return 0;
                case 4: {
                    std::string sysOut;
                    if (showSystemKeyboard(guide, text.c_str(), sysOut, 256)) {
                        text = sysOut;
                        return 1;
                    }
                    return 0;
                }
                case 5: return 1;
            }
            return 0;
        };

        if (kDown & HidNpadButton_A) {
            if (triggerKey(curRow, curCol) == 1) {
                outText = text;
                return true;
            }
        }

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) return false;
            if (ev.type == SDL_FINGERDOWN) {
                int tx = static_cast<int>(ev.tfinger.x * 1280);
                int ty = static_cast<int>(ev.tfinger.y * 720);
                if (ty >= kBoxY + 130 && ty < kBoxY + 130 + 4 * 68) {
                    int row = (ty - (kBoxY + 130)) / 68;
                    int col = (tx - (kBoxX + 24)) / 84;
                    if (row >= 0 && row < 4 && col >= 0 && col < 12) {
                        curRow = row; curCol = col;
                        triggerKey(row, col);
                    }
                } else if (ty >= kBoxY + 410 && ty < kBoxY + 476) {
                    int col = (tx - (kBoxX + 24)) / 168;
                    if (col >= 0 && col < 6) {
                        curRow = 4; curCol = col;
                        if (triggerKey(4, col) == 1) {
                            outText = text;
                            return true;
                        }
                    }
                }
            }
        }

        // Draw dimmed background + keyboard panel
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(r, 0, 0, 0, 150);
        SDL_Rect dim{0, 0, 1280, 720};
        SDL_RenderFillRect(r, &dim);

        drawStyledBox(r, kBoxX, kBoxY, kBoxW, kBoxH, 1, pal.bgSidebar);
        drawStyledBox(r, kBoxX, kBoxY, kBoxW, 50, 2, pal.bgHeader);
        drawKbdText(r, fontTitle, std::string(guide) + (isRu ? "  [RU ЙЦУКЕН]" : "  [EN QWERTY]"), kBoxX + 20, kBoxY + 12, pal.accent);
        drawKbdText(r, fontSmall, "[Y] RU/EN  [L] Shift  [X] Space  [B] Bksp  [ZL] SysKbd  [+] OK  [-] Cancel", kBoxX + 490, kBoxY + 17, pal.textSecondary);

        // Input box
        drawStyledBox(r, kBoxX + 24, kBoxY + 64, kBoxW - 48, 52, 1, pal.bgInput);
        drawKbdText(r, fontRegular, text.empty() ? "_" : (text + "|"), kBoxX + 38, kBoxY + 78, pal.textPrimary);

        // Character keys
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 12; ++col) {
                int kx = kBoxX + 24 + col * 84;
                int ky = kBoxY + 130 + row * 68;
                bool sel = (curRow == row && curCol == col);
                drawStyledBox(r, kx, ky, 76, 58, 1, sel ? pal.accent : pal.bgBubbleIn);
                const char* ch = isRu ? (shift ? kRowsRuUpper[row][col] : kRowsRuLower[row][col])
                                      : (shift ? kRowsEnUpper[row][col] : kRowsEnLower[row][col]);
                drawKbdText(r, fontTitle, ch, kx + 28, ky + 14, sel ? pal.badgeText : pal.textPrimary);
            }
        }

        // Action row
        for (int col = 0; col < 6; ++col) {
            int kx = kBoxX + 24 + col * 168;
            int ky = kBoxY + 412;
            bool sel = (curRow == 4 && curCol == col);
            SDL_Color bg = sel ? pal.accent : (col == 5 ? pal.badgeBg : pal.bgHeader);
            drawStyledBox(r, kx, ky, 158, 58, 1, bg);
            const char* lbl = (col == 1) ? (isRu ? "Lang: RU" : "Lang: EN") : actionLabels[col];
            drawKbdText(r, fontRegular, lbl, kx + 22, ky + 18, sel ? pal.badgeText : pal.textPrimary);
        }

        SDL_RenderPresent(r);
    }
    return false;
}
