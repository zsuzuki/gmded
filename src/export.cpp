#include "editor.hpp"

#include <md4c-html.h>
#include <algorithm>
#include <filesystem>
#include <limits>
#include <stdexcept>

namespace gmd {
namespace fs = std::filesystem;
using std::string;

namespace {
constexpr unsigned flags = MD_FLAG_TABLES | MD_FLAG_TASKLISTS | MD_FLAG_STRIKETHROUGH |
                           MD_FLAG_PERMISSIVEAUTOLINKS | MD_FLAG_NOHTML;
constexpr SV languages[] = {"", "ja-JP", "en-US", "zh-CN", "zh-TW", "ko-KR"};

// Keep the original YAML (including the theme) for Marp. Only the body should
// influence language detection when a short deck has a long stylesheet.
struct Source {
    SV header, body, language;
};

Source splitSource(SV markdown) {
    if (markdown.starts_with("\xef\xbb\xbf")) markdown.remove_prefix(3);
    if (!markdown.starts_with("---\n") && !markdown.starts_with("---\r\n")) return {{}, markdown, {}};
    SV rest = markdown.substr(markdown.find('\n') + 1);
    bool metadata = false;
    SV language;
    while (!rest.empty()) {
        size_t end = rest.find('\n');
        SV line = rest.substr(0, end);
        line = line.substr(0, line.find_last_not_of(" \t\r") + 1);
        rest.remove_prefix(end == SV::npos ? rest.size() : end + 1);
        if (line == "---" || line == "...") {
            if (metadata) return {markdown.substr(0, markdown.size() - rest.size()), rest, language};
            break;
        }
        if (line.empty() || line.front() == '#') continue;
        if (!metadata && line.find(':') == SV::npos) break;
        metadata = true;
        if (line.starts_with("lang:")) {
            size_t start = line.find_first_not_of(" \t\"'", 5);
            if (start == SV::npos) continue;
            SV tag = line.substr(start, line.find_first_of(" \t\"'#", start) - start);
            for (SV known : languages)
                if (tag == known || (tag == known.substr(0, 2) && tag != "zh")) language = known;
        }
    }
    return {{}, markdown, {}};
}

string slideSource(SV markdown, SV language) {
    auto source = splitSource(markdown);
    string out(source.header);
    if (!out.empty() && !out.ends_with('\n')) out += '\n';
    out += "<!-- lang: " + string(language) + " -->\n\n";
    if (language == "ja-JP" && markdown.find("font-family") == SV::npos)
        out += "<style>section { font-family: \"Hiragino Sans\", \"Yu Gothic\", sans-serif; }</style>\n\n";
    out += source.body;
    return out;
}

MD_SIZE inputSize(SV markdown) {
    if (markdown.size() > std::numeric_limits<MD_SIZE>::max())
        throw std::runtime_error("文書が大きすぎてエクスポートできません");
    return static_cast<MD_SIZE>(markdown.size());
}

// The parser gives us visible prose without link destinations, code or list markers.
string sample(SV markdown) {
    auto block = [](MD_BLOCKTYPE, void*, void*) { return 0; };
    auto span = [](MD_SPANTYPE, void*, void*) { return 0; };
    auto text = [](MD_TEXTTYPE type, const char* p, MD_SIZE n, void* arg) {
        auto& out = *static_cast<string*>(arg);
        SV part(p, n);
        if (type != MD_TEXT_NORMAL || part.starts_with("https://") || part.starts_with("http://")) return 0;
        size_t count = std::min<size_t>(n, 32768 - out.size());
        while (count && count < n && (p[count] & 0xc0) == 0x80) --count;
        out.append(p, count);
        out += ' ';
        return out.size() >= 32768 ? 1 : 0;
    };
    // Recognize HTML here so Marp directives and <style> are not counted as prose.
    MD_PARSER parser{0, flags & ~MD_FLAG_NOHTML, block, block, span, span, text, nullptr, nullptr};
    string result;
    if (md_parse(markdown.data(), inputSize(markdown), &parser, &result) < 0)
        throw std::runtime_error("Markdown を解析できません");
    return result;
}

string escaped(SV text) {
    string out;
    for (char c : text) {
        if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '&') out += "&amp;";
        else out += c;
    }
    return out;
}
}

void ExportMenu::open(SV markdown) {
    auto source = splitSource(markdown);
    detected = recognizeLanguage(sample(source.body), eastAsian);
    if (!source.language.empty()) detected = source.language;
    active = true;
    selected = 0;
    choice = 0;
}

std::vector<string> ExportMenu::items() const {
    std::vector<string> result;
    for (const auto& entry : formats)
        result.push_back(string(1, entry.key) + "  " + string(entry.name));
    return result;
}

void ExportMenu::cycle(int direction) {
    constexpr int count = std::size(languages);
    choice = (choice + direction + count) % count;
}

string ExportMenu::language() const {
    return choice ? string(languages[choice]) : detected;
}

string ExportMenu::label() const {
    return (choice ? "言語 " : "自動 ") + language();
}

string ExportMenu::outputLabel() const {
    if (item().format != Format::Docx) return language();
    return language() + (item().target == DocxTarget::Windows ? " Windows" : " Mac");
}

string exportHTML(SV markdown, SV title, SV language) {
    string out = "<!doctype html>\n<html lang=\"" + string(language) + "\">\n<head>\n"
        "<meta charset=\"utf-8\">\n<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
        "<meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none'; "
        "style-src 'unsafe-inline'; img-src 'self' data:; base-uri 'none'\">\n"
        "<title>" + escaped(title) + "</title>\n";
    out += R"(<style>
:root{color-scheme:light dark;--line:#d9e2e4;--wash:#f3f6f7;--accent:#086b71}
body{margin:0 auto;padding:clamp(1rem,5vw,4rem);max-width:48rem;overflow-wrap:anywhere;
font:1rem/1.85 system-ui,sans-serif;color:#243239;background:white}
html:lang(ja) body{font-family:system-ui,"Hiragino Sans","Yu Gothic",Meiryo,sans-serif;line-break:strict}
html:lang(zh-CN) body{font-family:system-ui,"PingFang SC","Microsoft YaHei",sans-serif}
html:lang(zh-TW) body{font-family:system-ui,"PingFang TC","Microsoft JhengHei",sans-serif}
html:lang(ko) body{font-family:system-ui,"Apple SD Gothic Neo","Malgun Gothic",sans-serif}
h1,h2,h3,h4{line-height:1.45;margin:1.6em 0 .6em;text-wrap:balance}
h1{font-size:2em}h2{font-size:1.4em}body>:first-child{margin-top:0}
a{color:var(--accent);text-underline-offset:.18em}
blockquote{border-left:4px solid var(--accent);padding:0 1em;margin:1.4em 0}
pre,code{font: .92em/1.6 ui-monospace,Menlo,monospace;background:var(--wash);border-radius:.3em}
code{padding:.12em .32em}pre{padding:1em;overflow:auto}pre code{padding:0;font-size:inherit}
table{border-collapse:collapse;display:block;overflow:auto}
th,td{border:1px solid var(--line);padding:.35em .85em}th{background:var(--wash)}
hr{border:0;border-top:1px solid var(--line)}img{max-width:100%}ul,ol{padding-left:1.7em}
li.task-list-item{list-style:none}
@media screen and (prefers-color-scheme:dark){
:root{--line:#3b5058;--wash:#223036;--accent:#70d5cb}body{background:#162126;color:#e4ecef}}
@page{size:A4;margin:20mm 21mm}
@media print{
body{padding:0;max-width:none;print-color-adjust:exact}
h1,h2,h3,h4,h5,h6{break-after:avoid}
pre{white-space:pre-wrap;overflow:visible}tr,pre,blockquote{break-inside:avoid}
table{display:table;overflow:visible;max-width:100%}}
</style>
</head>
<body>
)";
    auto emit = [](const char* data, MD_SIZE n, void* arg) { static_cast<string*>(arg)->append(data, n); };
    if (md_html(markdown.data(), inputSize(markdown), emit, &out, flags, MD_HTML_FLAG_SKIP_UTF8_BOM))
        throw std::runtime_error("HTML を生成できません");
    out += "</body>\n</html>\n";
    return out;
}

void Editor::exportKey(int code) {
    auto& menu = ui.exporting;
    constexpr int count = std::size(ExportMenu::formats);
    switch (code) {
    case Up: case ctrl('p'): case BackTab: menu.selected = (menu.selected + count - 1) % count; return;
    case Down: case ctrl('n'): case '\t': menu.selected = (menu.selected + 1) % count; return;
    case Left: case ctrl('b'): menu.cycle(-1); return;
    case Right: case ctrl('f'): menu.cycle(1); return;
    case '\r': case '\n': break;
    default: {
        int i = 0;
        while (i < count && menu.formats[i].key != code) ++i;
        if (i == count) return;
        menu.selected = i;
    }
    }
    menu.active = false;
    mode = Mode::ExportPath;
    ui.prompt = "出力先 " + menu.outputLabel();
    fs::path dest(file.name.empty() ? "無題" : file.name);
    dest.replace_extension();
    if (menu.item().format == Format::SlidePDF) dest += "-slides";
    dest += menu.item().extension;
    if (dest == file.name) {
        dest.replace_extension();
        dest += "-export";
        dest += menu.item().extension;
    }
    ui.input = dest.string();
    ui.inputByte = ui.input.size();
}

void Editor::writeExport(bool confirmed) {
    mode = Mode::Edit;
    ui.prompt.clear();
    auto& menu = ui.exporting;
    try {
        if (!confirmed) {
            if (ui.input.empty()) throw std::runtime_error("出力先を指定してください");
            fs::path dest(ui.input);
            if (!dest.has_filename() || dest.filename() == "." || dest.filename() == "..")
                throw std::runtime_error("ファイル名を指定してください");
            if (!dest.has_extension()) dest += menu.item().extension;
            output.emplace(dest.string());
            if (file.sameTarget(*output)) throw std::runtime_error("編集中のファイルには出力できません");
            if (output->exists()) {
                mode = Mode::OverwriteExport;
                ui.message = "上書きしますか？  y / n  " + output->name;
                return;
            }
        }
        auto markdown = doc.contents();
        auto lang = menu.language();
        auto format = menu.item().format;
        string result;
        if (format == Format::Docx) result = exportDocx(markdown, lang, menu.eastAsian, menu.item().target);
        else if (format == Format::HTML || format == Format::PDF)
            result = exportHTML(markdown, fs::path(output->name).stem().string(), lang);
        else result = slideSource(markdown, lang);
        if (format != Format::HTML && format != Format::Docx) {
            menu.job = startBrowserExport(format, result, lang);
            ui.message = string(menu.item().name) + " を書き出し中…  C-g 中止";
            return;
        }
        output->save(result);
        ui.message = "書き出しました  " + menu.outputLabel() + "  " + output->name;
    } catch (const std::exception& e) {
        ui.message = e.what();
    }
    output.reset();
}

bool Editor::advanceExport() {
    auto& menu = ui.exporting;
    if (!menu.job || menu.job->running()) return false;
    try {
        // Save As may have changed the document path while Chrome was running.
        if (file.sameTarget(*output)) throw std::runtime_error("編集中のファイルには出力できません");
        output->save(menu.job->result());
        ui.message = "書き出しました  " + menu.language() + "  " + output->name;
    } catch (const std::exception& e) {
        ui.message = e.what();
    }
    menu.job.reset();
    output.reset();
    return true;
}
}
