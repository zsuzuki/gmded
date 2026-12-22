#pragma once

#include "text.hpp"
#include <memory>

namespace gmd {
enum class Format { HTML, Docx, PDF, SlidePDF, PowerPoint };
enum class DocxTarget { Windows, Mac };

struct ExportChoice {
    Format format;
    char key;
    SV name, extension;
    DocxTarget target = DocxTarget::Windows;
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
        {Format::Docx,       'd', "Word (DOCX) Windows",  ".docx", DocxTarget::Windows},
        {Format::Docx,       'm', "Word (DOCX) Mac",      ".docx", DocxTarget::Mac},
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
    std::string outputLabel() const;
    const ExportChoice& item() const { return formats[selected]; }
    std::vector<std::string> items() const;
};

std::string recognizeLanguage(SV prose, std::string& eastAsian);
std::string exportHTML(SV markdown, SV title, SV language);
std::string exportDocx(SV markdown, SV language, SV eastAsian, DocxTarget target);
std::unique_ptr<BrowserExport> startBrowserExport(Format format, SV input, SV language);
}
