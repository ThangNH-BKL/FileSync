#pragma once
#include <afxdialogex.h>
#include <initializer_list>

namespace fsyn {

inline bool IsHighContrastEnabled() {
    HIGHCONTRASTW settings{};
    settings.cbSize = sizeof(settings);
    return ::SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(settings), &settings, 0) &&
           (settings.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

inline void SetTokenVisible(CWnd& edit, bool visible) {
    edit.SendMessage(EM_SETPASSWORDCHAR, visible ? 0 : 0x25CF);
    edit.Invalidate();
}

class DashboardAppearance {
public:
    void Apply(CDialogEx& dialog, UINT title, std::initializer_list<UINT> headings) {
        RefreshColors(dialog);
        CFont* font = dialog.GetFont();
        LOGFONTW lf{};
        if (!font || !font->GetLogFont(&lf)) return;
        lf.lfWeight = FW_SEMIBOLD;
        if (headingFont_.CreateFontIndirectW(&lf)) {
            for (const auto id : headings) {
                if (auto* control = dialog.GetDlgItem(id)) control->SetFont(&headingFont_);
            }
        }
        lf.lfHeight = ::MulDiv(lf.lfHeight, 17, 10);
        if (titleFont_.CreateFontIndirectW(&lf)) {
            if (auto* control = dialog.GetDlgItem(title)) control->SetFont(&titleFont_);
        }
    }

    void RefreshColors(CDialogEx& dialog) {
        highContrast_ = IsHighContrastEnabled();
        dialog.SetBackgroundColor(highContrast_ ? ::GetSysColor(COLOR_BTNFACE) : RGB(244, 247, 251));
    }

    void ColorText(CDC& dc, bool accent) const {
        if (!highContrast_) dc.SetTextColor(accent ? RGB(25, 74, 133) : RGB(23, 38, 58));
    }

    bool HighContrast() const { return highContrast_; }

private:
    CFont titleFont_;
    CFont headingFont_;
    bool highContrast_ = false;
};

} // namespace fsyn
