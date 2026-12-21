#include "dictionary.hpp"

#import <CoreServices/CoreServices.h>
#import <Foundation/Foundation.h>
#import <NaturalLanguage/NaturalLanguage.h>

namespace gmd {
namespace {
NSString* utf8(SV text) {
    return [[NSString alloc] initWithBytes:text.data() length:text.size() encoding:NSUTF8StringEncoding];
}

// Tokenize the whole logical line so a Japanese word need not be delimited
// by spaces. The editor uses UTF-8 bytes and NLTokenizer uses UTF-16 units.
NSString* wordAtPoint(const Document& doc, Pos& a, Pos& b) {
    SV line = doc[a.line].text;
    const auto& layout = doc.layout(a.line);
    size_t i = layout.at(a.byte);
    if (a.byte == line.size() || !isWord(layout.glyph(line, i))) {
        // At the end of a word, use the character immediately before point.
        if (!i || !isWord(layout.glyph(line, i - 1))) return nil;
        --i;
    }
    NSString* source = utf8(line);
    NSUInteger index = utf8(line.substr(0, layout.stops[i].byte)).length;
    NLTokenizer* tokenizer = [[NLTokenizer alloc] initWithUnit:NLTokenUnitWord];
    tokenizer.string = source;
    NSRange token = [tokenizer tokenRangeAtIndex:index];
    if (!token.length || !NSLocationInRange(index, token)) return nil;
    NSString* term = [source substringWithRange:token];
    a.byte = [[source substringToIndex:token.location] lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
    b.byte = a.byte + [term lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
    return term;
}

std::string definitionText(NSString* term) {
    NSString* text = CFBridgingRelease(DCSCopyTextDefinition(nullptr, (__bridge CFStringRef)term,
                                                             CFRangeMake(0, term.length)));
    text = [text stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    return text.length ? text.UTF8String : "";
}
}

std::unique_ptr<DictionaryLookup> lookupDictionary(const Document& doc) {
    @autoreleasepool {
        auto [a, b] = doc.region();
        NSString* term = a == b ? wordAtPoint(doc, a, b) : utf8(doc.slice(a, b));
        term = [term stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
        if (!term.length) return {};
        term = term.precomposedStringWithCanonicalMapping;
        auto lookup = std::make_unique<DictionaryLookup>();
        lookup->range = {a, b};
        lookup->term = term.UTF8String;
        lookup->current().show(definitionText(term));
        return lookup;
    }
}
}
