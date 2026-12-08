#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cwctype>
#endif
namespace modern_playlist {
inline constexpr unsigned search_delay_ms=500, incremental_idle_ms=1000, search_history_delay_ms=3000;
struct search_field_definition { const wchar_t* label; const char* pattern; };
// Append entries to preserve saved field IDs. Path includes directory and filename.
inline constexpr search_field_definition search_fields[]={
    {L"All fields",""}, {L"Artist","[%artist%]"}, {L"Title","[%title%]"}, {L"Album","[%album%]"},
    {L"Genre","[%genre%]"}, {L"Album Artist","[%album artist%]"}, {L"Comment","[%comment%]"}, {L"Path","%path%"}};
inline constexpr unsigned search_field_count=sizeof(search_fields)/sizeof(search_fields[0]);
inline constexpr const wchar_t* search_scopes[]={L"Current playlist",L"Media library"};
struct search_settings {
    bool visible=true;
    unsigned field=0, scope=0, typing_field=1; // 1..7: metadata; search_field_count: group key.
    uint32_t color=0x0066d9ff; // COLORREF: warm yellow
};
// Scope highlights to metadata supplied by the display format. Mixed-field
// formats are conservative: a scoped query must never mark unrelated metadata.
inline uint32_t search_format_fields(const std::string& pattern) {
    uint32_t fields=0;
    auto add=[&](std::string name) {
        for(auto& c:name) if(c>='A' && c<='Z') c+=char('a'-'A');
        const char* names[]={"","artist","title","album","genre","album artist","comment","path"};
        for(unsigned i=1;i<search_field_count;++i) if(name==names[i]) fields|=1U<<i;
        if(name=="filename" || name=="filename_ext" || name=="directoryname") fields|=1U<<7;
    };
    bool quoted=false;
    for(size_t i=0;i<pattern.size();++i) {
        if(pattern[i]=='\'') {quoted=!quoted;continue;}
        if(quoted) continue;
        if(pattern[i]=='/' && i+1<pattern.size() && pattern[i+1]=='/') {
            i=pattern.find_first_of("\r\n",i);if(i==std::string::npos)break;continue;
        }
        if(pattern[i]=='%') {
            const auto end=pattern.find('%',i+1);if(end==std::string::npos)break;
            add(pattern.substr(i+1,end-i-1));i=end;
        } else if(pattern[i]=='$') {
            const auto end=pattern.find('(',i+1);if(end==std::string::npos)continue;
            auto function=pattern.substr(i+1,end-i-1);
            for(auto& c:function)if(c>='A' && c<='Z')c+=char('a'-'A');
            if(function!="meta" && function!="meta_sep")continue;
            auto stop=pattern.find_first_of(",)",end+1);if(stop==std::string::npos)continue;
            auto name=pattern.substr(end+1,stop-end-1);
            const auto first=name.find_first_not_of(" '\t"),last=name.find_last_not_of(" '\t");
            if(first!=std::string::npos)add(name.substr(first,last-first+1));
        }
    }
    // The built-in title fallback is still the Title field, whose native title
    // formatting already substitutes the filename when the tag is absent.
    if(pattern=="$if2(%title%,%filename_ext%)") return 1U<<2;
    return fields;
}
inline bool search_highlight_field(uint32_t fields,unsigned selected) {
    return selected==0 || (selected<search_field_count && fields==(1U<<selected));
}
struct text_match { size_t start, length; };
inline bool equal_search_text(const wchar_t* a,const wchar_t* b,size_t length) {
#ifdef _WIN32
    return CompareStringOrdinal(a,int(length),b,int(length),TRUE)==CSTR_EQUAL;
#else
    for(size_t i=0;i<length;++i) if(std::towlower(a[i])!=std::towlower(b[i])) return false;
    return true;
#endif
}
inline bool is_ascii_alnum(wchar_t ch) {
    return (ch>=L'0' && ch<=L'9') || (ch>=L'A' && ch<=L'Z') || (ch>=L'a' && ch<=L'z');
}
inline bool is_search_alnum(wchar_t ch) {
    if(ch<0x80) return is_ascii_alnum(ch);
    if(ch==0x00a0 || ch==0x00b7 || ch==0x3000) return false;
    if(ch>=0x2000 && ch<=0x206f) return false;
    if(ch>=0x3001 && ch<=0x303f) return false;
    if((ch>=0xff01 && ch<=0xff0f) || (ch>=0xff1a && ch<=0xff20) || (ch>=0xff3b && ch<=0xff40) || (ch>=0xff5b && ch<=0xff65)) return false;
    return true;
}
inline bool is_search_space(wchar_t ch) { return ch==L' ' || ch==L'\t'; }
inline std::vector<text_match> search_matches(const std::wstring& text,const std::vector<std::wstring>& terms) {
    std::vector<text_match> matches;
    const bool multi=terms.size()>1;
    for(size_t i=0;i<text.size();) {
        size_t length=0;
        for(const auto& term:terms) {
            if(term.empty() || term.size()>text.size()-i) continue;
            // In multi-term queries, single ASCII letters/digits (e.g. "A", "B", "I")
            // must match whole words rather than substrings inside unrelated words.
            if(multi && term.size()==1 && is_ascii_alnum(term[0])) {
                if((i>0 && is_ascii_alnum(text[i-1])) || (i+1<text.size() && is_ascii_alnum(text[i+1]))) continue;
            }
            if(equal_search_text(text.data()+i,term.data(),term.size())) length=std::max(length,term.size());
        }
        if(length) { matches.push_back({i,length}); i+=length; } else ++i;
    }
    if(multi && matches.size()>1) {
        // Keep multi-word matches highlighted continuously across spaces.
        std::vector<text_match> merged;
        merged.reserve(matches.size());
        merged.push_back(matches.front());
        for(size_t k=1;k<matches.size();++k) {
            auto& prev=merged.back();
            const size_t gap_start=prev.start+prev.length, gap_end=matches[k].start;
            bool spaces_only=gap_end>=gap_start;
            for(size_t p=gap_start;p<gap_end && spaces_only;++p) if(!is_search_space(text[p])) spaces_only=false;
            if(spaces_only) prev.length=matches[k].start+matches[k].length-prev.start;
            else merged.push_back(matches[k]);
        }
        return merged;
    }
    return matches;
}
inline bool search_prefix(const std::wstring& text,const std::wstring& prefix) {
    return !prefix.empty() && text.size()>=prefix.size() && equal_search_text(text.data(),prefix.data(),prefix.size());
}
// Only highlight literal free-text queries. The SDK owns the full query grammar;
// guessing positive operands in NOT/OR/title-format expressions is misleading.
inline std::vector<std::wstring> literal_search_terms(const std::wstring& query) {
    struct token { std::wstring text; bool quoted=false, has_alnum=false; };
    std::vector<token> raw;
    bool has_quoted=false, has_any_alnum=false;
    for(size_t i=0;i<query.size();) {
        if(is_search_space(query[i])) { ++i; continue; }
        std::wstring word; bool quoted=query[i]==L'"';
        if(quoted) {
            has_quoted=true;
            ++i; while(i<query.size() && query[i]!=L'"') word+=query[i++];
            if(i==query.size()) return {}; ++i;
        } else {
            while(i<query.size() && !is_search_space(query[i])) word+=query[i++];
            if(word.find_first_of(L"()%$\"\r\n")!=std::wstring::npos) return {};
            for(const auto* op:{L"AND",L"OR",L"NOT",L"IS",L"HAS",L"GREATER",L"LESS",L"EQUAL",L"PRESENT",L"MISSING",L"BEFORE",L"AFTER",L"SINCE",L"DURING",L"ALL"})
                if(word==op) return {};
        }
        if(!word.empty()) {
            const bool alnum=std::any_of(word.begin(),word.end(),is_search_alnum);
            if(alnum) has_any_alnum=true;
            raw.push_back({std::move(word),quoted,alnum});
        }
    }
    std::vector<std::wstring> terms;
    // Include the full trimmed query first when unquoted and multi-token so full
    // matches (including separators like " - ") highlight continuously.
    if(!has_quoted && raw.size()>1) {
        size_t first=0, last=query.size();
        while(first<last && is_search_space(query[first])) ++first;
        while(last>first && is_search_space(query[last-1])) --last;
        if(last>first) terms.push_back(query.substr(first,last-first));
    }
    for(auto& item:raw) {
        // Standalone punctuation tokens (e.g. "-" surrounded by spaces) are
        // separators, not independent highlight targets, unless the query has
        // no alphanumeric tokens or the punctuation was explicitly quoted.
        if(!item.quoted && !item.has_alnum && has_any_alnum) continue;
        terms.push_back(std::move(item.text));
    }
    return terms;
}
struct incremental_search {
    std::wstring text;
    uint64_t last_input=0;
    void clear() { text.clear(); last_input=0; }
    bool expired(uint64_t now) const { return !text.empty() && now-last_input>=incremental_idle_ms; }
    void input(wchar_t ch,uint64_t now) {
        if(expired(now)) clear();
        last_input=now;
        if(ch==L'\b') {
            if(!text.empty()) {
                const auto tail=text.back(); text.pop_back();
                if(tail>=0xdc00 && tail<=0xdfff && !text.empty() && text.back()>=0xd800 && text.back()<=0xdbff) text.pop_back();
            }
        } else if(ch>=L' ' && ch!=0x7f && text.size()<256) text+=ch;
    }
};
inline constexpr size_t max_search_history=16, max_search_history_length=80;
template<class String> inline size_t search_history_codepoints(const String& text) {
    size_t count=0;
    if constexpr (sizeof(typename String::value_type)==1) {
        for(const auto ch:text) if((static_cast<unsigned char>(ch)&0xc0)!=0x80) ++count;
    } else {
        for(const auto ch:text) if(static_cast<uint32_t>(ch)<0xdc00U || static_cast<uint32_t>(ch)>0xdfffU) ++count;
    }
    return count;
}
template<class String> inline bool record_search_history(std::vector<String>& history,const String& query,size_t limit=max_search_history,size_t max_length=max_search_history_length) {
    if(query.empty() || !limit) return false;
    auto is_space=[](auto ch) { return ch==' ' || ch=='\t' || ch=='\r' || ch=='\n'; };
    size_t first=0, last=query.size();
    while(first<last && is_space(query[first])) ++first;
    while(last>first && is_space(query[last-1])) --last;
    if(first>=last) return false;
    const String trimmed=query.substr(first,last-first);
    for(const auto ch:trimmed) if(ch=='\r' || ch=='\n') return false;
    if(max_length && search_history_codepoints(trimmed)>max_length) return false;
    history.erase(std::remove(history.begin(),history.end(),trimmed),history.end());
    history.insert(history.begin(),trimmed);
    if(history.size()>limit) history.resize(limit);
    return true;
}
template<class String> inline bool remove_search_history(std::vector<String>& history,size_t index) {
    if(index>=history.size()) return false;
    history.erase(history.begin()+ptrdiff_t(index));
    return true;
}
inline std::string serialize_search_history(const std::vector<std::string>& history) {
    std::string out;
    for(size_t i=0;i<history.size() && i<max_search_history;++i) {
        if(i) out+='\n';
        for(const char ch:history[i]) {
            if(ch=='\\') out+="\\\\";
            else if(ch=='\n') out+="\\n";
            else if(ch=='\r') out+="\\r";
            else out+=ch;
        }
    }
    return out;
}
inline std::vector<std::string> deserialize_search_history(const std::string& raw,size_t limit=max_search_history,size_t max_length=max_search_history_length) {
    std::vector<std::string> result;
    if(raw.empty() || !limit) return result;
    std::string item;
    auto push=[&]() {
        if(!item.empty() && result.size()<limit && item.find_first_of("\r\n")==std::string::npos &&
           (!max_length || search_history_codepoints(item)<=max_length) &&
           std::find(result.begin(),result.end(),item)==result.end())
            result.push_back(item);
        item.clear();
    };
    for(size_t i=0;i<raw.size();++i) {
        if(raw[i]=='\n') { push(); continue; }
        if(raw[i]=='\\' && i+1<raw.size()) {
            const char next=raw[++i];
            if(next=='n') item+='\n';
            else if(next=='r') item+='\r';
            else item+=next;
        } else item+=raw[i];
    }
    push();
    return result;
}
}
