#pragma once

#include "text.hpp"
#include <memory>

namespace gmd {
enum class Format { HTML, Docx, PDF, SlidePDF, PowerPoint };

struct ExportChoice {
    Format format;
    char key;
    SV name, extension;
};

// Only browser conversions need to keep an external process alive across frames.
struct BrowserExport {
    virtual ~BrowserExport() = default;
    virtual bool running() const = 0;
    virtual std::string result() const = 0;
};

struct ExportMenu {
    static constexpr ExportChoice formats[] = {
        {Format::HTML,       'h', "HTML",                 ".html"},
        {Format::Docx,       'd', "Word (DOCX)",          ".docx"},
        {Format::PDF,        'p', "PDF (A4)",             ".pdf"},
        {Format::SlidePDF,   's', "スライド PDF (Marp)",  ".pdf"},
        {Format::PowerPoint, 'x', "PowerPoint (PPTX, Marp)", ".pptx"},
    };
    bool active = false;
    int selected = 0;
    int choice = 0;
    std::string detected;
    std::string eastAsian;
    std::unique_ptr<BrowserExport> job;

    void open(SV markdown);
    void cycle(int direction);
    std::string language() const;
    std::string label() const;
    const ExportChoice& item() const { return formats[selected]; }
    std::vector<std::string> items() const;
};

std::string recognizeLanguage(SV prose, std::string& eastAsian);
std::string exportHTML(SV markdown, SV title, SV language);
std::string exportDocx(SV markdown, SV language, SV eastAsian);
std::unique_ptr<BrowserExport> startBrowserExport(Format format, SV input, SV language);
}
