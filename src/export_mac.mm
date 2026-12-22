#include "export.hpp"

#import <Foundation/Foundation.h>
#import <NaturalLanguage/NaturalLanguage.h>
#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <unistd.h>

namespace gmd {
using std::string;
namespace {
NSString* utf8(SV text) {
    return [[NSString alloc] initWithBytes:text.data() length:text.size() encoding:NSUTF8StringEncoding];
}
}

string recognizeLanguage(SV prose, string& eastAsian) {
    @autoreleasepool {
        NSString* text = utf8(prose);
        size_t kana = 0, han = 0, hangul = 0, latin = 0;
        for (NSUInteger i = 0; i < text.length; ++i) {
            unichar c = [text characterAtIndex:i];
            if ((0x3041 <= c && c <= 0x30fa) || (0xff66 <= c && c <= 0xff9f)) ++kana;
            else if (0x3400 <= c && c <= 0x9fff) ++han;
            else if (0xac00 <= c && c <= 0xd7a3) ++hangul;
            else if (('a' <= c && c <= 'z') || ('A' <= c && c <= 'Z')) ++latin;
        }
        // An English document can still contain Japanese names and vice versa.
        eastAsian = hangul > kana ? "ko-KR" : kana || han ? "ja-JP" : "";
        if (!text.length) return "ja-JP";
        NLLanguageRecognizer* recognizer = [NLLanguageRecognizer new];
        [recognizer processString:text];
        NSString* language = recognizer.dominantLanguage;
        if (kana && ([language hasPrefix:@"zh"] || (kana + han) * 3 >= latin + hangul))
            return "ja-JP";
        if (hangul && hangul >= han + kana && hangul * 3 >= latin) return "ko-KR";
        // Short headings such as "日本語資料" and "Word 設定" can be ambiguous.
        // Prefer Japanese unless the recognizer has strong evidence for Chinese.
        if (han && han <= 12 && !hangul && latin <= 16) {
            auto scores = [recognizer languageHypothesesWithMaximum:3];
            if (![language hasPrefix:@"zh"] || [scores[language] doubleValue] < 0.95)
                return "ja-JP";
        }
        if ([language isEqual:NLLanguageJapanese]) return "ja-JP";
        if ([language hasPrefix:@"zh"]) {
            eastAsian = [language isEqual:NLLanguageTraditionalChinese] ? "zh-TW" : "zh-CN";
            return eastAsian;
        }
        if ([language isEqual:NLLanguageKorean]) return "ko-KR";
        if ([language isEqual:NLLanguageEnglish]) return "en-US";
        if (!language || [language isEqual:NLLanguageUndetermined]) return latin ? "en-US" : "ja-JP";
        return string(language.UTF8String);
    }
}

namespace {
// Converters only see fixed filenames in a private directory.
// The destination is committed by File::save after all stages succeed.
struct Scratch {
    string path;
    Scratch() : path([NSTemporaryDirectory() stringByAppendingPathComponent:@"gmded.XXXXXX"].fileSystemRepresentation) {
        if (!mkdtemp(path.data())) throw std::runtime_error("書き出し用の一時フォルダを作成できません");
    }
    ~Scratch() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

void writeInput(NSString* path, SV source) {
    NSData* input = [NSData dataWithBytesNoCopy:const_cast<char*>(source.data())
                                        length:source.size() freeWhenDone:NO];
    if (![input writeToFile:path atomically:NO])
        throw std::runtime_error("書き出し用の原稿を作成できません");
}

NSTask* launch(NSString* dir, NSString* executable, NSArray<NSString*>* args, id errors) {
    NSTask* task = [NSTask new];
    task.executableURL = [NSURL fileURLWithPath:executable];
    task.arguments = args;
    task.currentDirectoryURL = [NSURL fileURLWithPath:dir isDirectory:YES];
    task.standardInput = [NSFileHandle fileHandleWithNullDevice];
    task.standardOutput = [NSFileHandle fileHandleWithNullDevice];
    task.standardError = errors;
    NSError* error = nil;
    if (![task launchAndReturnError:&error])
        throw std::runtime_error("変換ツールを起動できません");
    return task;
}

void run(NSString* dir, NSString* executable, NSArray<NSString*>* args) {
    NSPipe* errors = [NSPipe pipe];
    NSTask* task = launch(dir, executable, args, errors);
    NSData* log = [errors.fileHandleForReading readDataToEndOfFile];
    [task waitUntilExit];
    if (task.terminationStatus == 0) return;
    if ([executable isEqualToString:@"/usr/bin/env"] && task.terminationStatus == 127)
        throw std::runtime_error("DOCX には Pandoc が必要です  brew install pandoc");
    NSString* detail = [[NSString alloc] initWithData:log encoding:NSUTF8StringEncoding];
    if (!detail.length) throw std::runtime_error("DOCX を生成できません");
    throw std::runtime_error("DOCX 変換失敗  " + string([detail componentsSeparatedByString:@"\n"].firstObject.UTF8String));
}

NSString* chromePath() {
    for (NSString* apps in @[@"/Applications", [NSHomeDirectory() stringByAppendingPathComponent:@"Applications"]]) {
        NSString* path = [apps stringByAppendingPathComponent:@"Google Chrome.app/Contents/MacOS/Google Chrome"];
        if ([[NSFileManager defaultManager] isExecutableFileAtPath:path]) return path;
    }
    throw std::runtime_error("Google Chrome が必要です  brew install --cask google-chrome");
}

class ChromeExport final : public BrowserExport {
    using Clock = std::chrono::steady_clock;
    Scratch scratch;
    NSTask* task = nil;
    NSString* destination;
    Format format;
    Clock::time_point deadline = Clock::now() + std::chrono::minutes(2);
public:
    ChromeExport(Format type, SV input, SV language) : format(type) {
        NSString* chrome = chromePath();
        NSString* dir = utf8(scratch.path);
        bool pptx = format == Format::PowerPoint;
        NSString* name = pptx ? @"result.pptx" : @"result.pdf";
        destination = [dir stringByAppendingPathComponent:name];
        NSFileHandle* null = [NSFileHandle fileHandleWithNullDevice];
        if (format == Format::PDF) {
            NSString* html = [dir stringByAppendingPathComponent:@"input.html"];
            writeInput(html, input);
            NSString* profile = [dir stringByAppendingPathComponent:@"profile"];
            task = launch(dir, chrome, @[@"--headless", @"--no-first-run", @"--no-default-browser-check",
                @"--disable-background-networking", @"--disable-sync", @"--no-pdf-header-footer",
                [@"--user-data-dir=" stringByAppendingString:profile],
                [@"--print-to-pdf=" stringByAppendingString:destination],
                [NSURL fileURLWithPath:html].absoluteString], null);
        } else {
            writeInput([dir stringByAppendingPathComponent:@"input.md"], input);
            // Use a private config instead of loading JavaScript from the project directory.
            NSDictionary* options = @{@"lang":utf8(language), @"html":@NO, @"allowLocalFiles":@NO};
            NSData* config = [NSJSONSerialization dataWithJSONObject:options options:0 error:nil];
            if (![config writeToFile:[dir stringByAppendingPathComponent:@"marp.json"] atomically:NO])
                throw std::runtime_error("Marp の設定を作成できません");
            task = launch(dir, @"/usr/bin/env", @[@"marp", @"--config-file", @"marp.json",
                @"--browser", @"chrome", @"--browser-path", chrome, pptx ? @"--pptx" : @"--pdf",
                @"--output", name, @"input.md"], null);
        }
    }

    ~ChromeExport() override {
        @autoreleasepool {
            if (task.running) [task terminate];
        }
    }

    bool running() const override {
        @autoreleasepool {
            return task.running && Clock::now() < deadline;
        }
    }

    string result() const override {
        @autoreleasepool {
            if (task.running) throw std::runtime_error("書き出しがタイムアウトしました");
            if (format != Format::PDF && task.terminationStatus == 127)
                throw std::runtime_error("Marp CLI が必要です  brew install marp-cli");
            NSData* data = [NSData dataWithContentsOfFile:destination];
            SV magic = format == Format::PowerPoint ? "PK\x03\x04" : "%PDF-";
            if (task.terminationStatus || !data.length ||
                !SV(static_cast<const char*>(data.bytes), data.length).starts_with(magic))
                throw std::runtime_error(format == Format::PDF ? "Chrome で PDF を生成できません" :
                                         "Marp でスライドを生成できません。原稿の設定を確認してください");
            return string(static_cast<const char*>(data.bytes), data.length);
        }
    }
};

void setAttribute(NSXMLElement* node, NSString* name, NSString* value) {
    NSXMLNode* attr = [node attributeForName:name];
    if (attr) attr.stringValue = value;
    else [node addAttribute:(NSXMLNode*)[NSXMLNode attributeWithName:name stringValue:value]];
}

struct DocxFont {
    NSString* script;
    NSString* face;
};

DocxFont docxFont(SV language, DocxTarget target) {
    bool windows = target == DocxTarget::Windows;
    if (language == "ja-JP") return {@"Jpan", windows ? @"Yu Gothic" : @"Hiragino Sans"};
    if (language == "zh-CN") return {@"Hans", windows ? @"Microsoft YaHei" : @"PingFang SC"};
    if (language == "zh-TW") return {@"Hant", windows ? @"Microsoft JhengHei" : @"PingFang TC"};
    if (language == "ko-KR") return {@"Hang", windows ? @"Malgun Gothic" : @"Apple SD Gothic Neo"};
    return {};
}

void localize(NSString* dir, SV lang, SV eastAsian, DocxTarget target) {
    auto read = [&](NSString* part) {
        auto path = [dir stringByAppendingPathComponent:part];
        auto xml = [[NSXMLDocument alloc] initWithContentsOfURL:[NSURL fileURLWithPath:path]
                            options:NSXMLNodeLoadExternalEntitiesNever error:nil];
        if (!xml) throw std::runtime_error("DOCX の書式を読み込めません");
        return xml;
    };
    auto save = [&](NSString* part, NSXMLDocument* xml) {
        if (![xml.XMLData writeToFile:[dir stringByAppendingPathComponent:part] atomically:YES])
            throw std::runtime_error("DOCX の書式を更新できません");
    };
    // An explicit CJK language wins. Otherwise keep the detected language
    // of names and other East Asian text within a predominantly Latin document.
    auto font = docxFont(lang, target);
    if (font.face) eastAsian = lang;
    else font = docxFont(eastAsian, target);
    auto setLanguage = [&](NSXMLDocument* xml, NSString* xpath) {
        NSArray* languages = [xml nodesForXPath:xpath error:nil];
        if (!languages.count) throw std::runtime_error("DOCX の言語情報を設定できません");
        for (NSXMLElement* node in languages) {
            setAttribute(node, @"w:val", utf8(lang));
            if (font.face) setAttribute(node, @"w:eastAsia", utf8(eastAsian));
            else [node removeAttributeForName:@"w:eastAsia"];
        }
    };
    auto styles = read(@"word/styles.xml");
    auto settings = read(@"word/settings.xml");
    setLanguage(styles, @"//w:lang");
    setLanguage(settings, @"//w:themeFontLang");
    if (font.face) {
        NSArray* fonts = [styles nodesForXPath:@"//w:rFonts" error:nil];
        if (!fonts.count) throw std::runtime_error("DOCX のフォントを設定できません");
        for (NSXMLElement* node in fonts) {
            // A theme font takes precedence over an explicit East Asian font.
            [node removeAttributeForName:@"w:eastAsiaTheme"];
            setAttribute(node, @"w:eastAsia", font.face);
        }
        // Keep theme-based headings and body text in sync with the explicit styles.
        auto theme = read(@"word/theme/theme1.xml");
        for (NSXMLElement* node in [theme nodesForXPath:@"//a:font" error:nil]) {
            if ([[node attributeForName:@"script"].stringValue isEqualToString:font.script])
                setAttribute(node, @"typeface", font.face);
        }
        save(@"word/theme/theme1.xml", theme);
    }
    save(@"word/styles.xml", styles);
    save(@"word/settings.xml", settings);
}
}

std::unique_ptr<BrowserExport> startBrowserExport(Format format, SV input, SV language) {
    @autoreleasepool {
        return std::make_unique<ChromeExport>(format, input, language);
    }
}

string exportDocx(SV markdown, SV language, SV eastAsian, DocxTarget target) {
    @autoreleasepool {
        Scratch scratch;
        NSString* dir = utf8(scratch.path);
        writeInput([dir stringByAppendingPathComponent:@"input.md"], markdown);
        run(dir, @"/usr/bin/env", @[@"pandoc", @"--sandbox", @"--from=gfm-raw_html", @"--to=docx",
             @"-M", [@"lang=" stringByAppendingString:utf8(language)], @"--output=result.docx", @"input.md"]);
        NSArray* parts = @[@"result.docx", @"word/styles.xml", @"word/settings.xml", @"word/theme/theme1.xml"];
        run(dir, @"/usr/bin/unzip", [@[@"-oq"] arrayByAddingObjectsFromArray:parts]);
        localize(dir, language, eastAsian, target);
        run(dir, @"/usr/bin/zip", [@[@"-qX"] arrayByAddingObjectsFromArray:parts]);
        NSData* data = [NSData dataWithContentsOfFile:[dir stringByAppendingPathComponent:@"result.docx"]];
        if (!data.length) throw std::runtime_error("DOCX を読み込めません");
        return string(static_cast<const char*>(data.bytes), data.length);
    }
}
}
