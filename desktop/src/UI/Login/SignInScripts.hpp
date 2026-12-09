#pragma once

// The scripts and pure helpers both Google sign-in transports share: the
// embedded WebView2 pane and the Chromium fallback that runs when there is no
// WebView2 Runtime on the machine. One copy each is the point -- the page probe
// that reads the ltoken reply, the script that types the email address and the
// JSON escaper must not drift between the two browsers, so they live here.
//
// The scripts are plain JS with no backslashes outside the escapes below, so
// tools/check-google-typing.mjs can lift kEmailTypeScript out of this file and
// run it against a fake DOM, the same way the chooser script is checked.

#include <cstddef>
#include <string>
#include <string_view>

namespace zephyr::ui::signin {

/// The Growtopia hosts whose cookies carry the ltoken. The token is set as a
/// cookie scoped to the game's web domain after a successful sign-in; reading it
/// back out of the cookie store is exactly what the reference tools do (they
/// reach the same store through Selenium/CDP, the WebView2 pane reaches it
/// through CookieManager, the Chromium fallback through CDP).
inline bool isGrowtopiaHost(const std::wstring& url) {
    return url.find(L"growtopiagame.com") != std::wstring::npos ||
           url.find(L"growtopia1.com") != std::wstring::npos;
}

inline std::wstring widen(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), size);
    return out;
}

/// Returns the visible text of the page and of every same-origin frame, joined.
///
/// The ltoken reply is a JSON document, but the token is not always in the
/// top-level one: the web login posts its `validate` form from inside the page,
/// and a reply can land in a frame while the outer document stays the form. A
/// search of `document.body` alone then finds nothing while the user is looking
/// straight at the token, so the frames are read too.
inline constexpr wchar_t kPageTextProbe[] =
    L"(function(){"
    L"var parts=[];"
    L"function push(d){try{if(!d||!d.body){return;}"
    L"var t=d.body.innerText||d.body.textContent;"
    L"if(t){parts.push(t);}}catch(e){}}"
    L"push(document);"
    L"var f=document.querySelectorAll('iframe');"
    L"for(var i=0;i<f.length;i++){try{push(f[i].contentDocument);}catch(e){}}"
    L"return parts.join('\\n');})()";

/// Types `SYLPHE_EMAIL` into Google's identifier field, one character at a
/// time with a randomised pause (35..129 ms), with a longer pause (120..299 ms
/// extra) after '@' and '.' so the address arrives in pieces like a person
/// typing it. The field is a controlled component: assigning `.value` alone does
/// not update the page's model, so each character goes through
/// `execCommand('insertText')` (which fires the right input events) with a
/// `.value` + synthetic `input` fallback. It never presses Next -- that press is
/// the user's, so a typo is visible before the page moves on.
inline constexpr wchar_t kEmailTypeScript[] =
    L"(function(){"
    L"var input=document.querySelector('input[type=email]')"
    L"||document.querySelector('input[name=identifier]')"
    L"||document.querySelector('input[type=text]');"
    L"if(!input){return 'noinput';}"
    L"if(input.value){return 'filled';}"
    L"var text=SYLPHE_EMAIL;"
    L"if(!text){return 'noinput';}"
    L"input.focus();"
    L"var i=0;"
    L"function tick(){"
    L"if(i>=text.length){return;}"
    L"var ch=text.charAt(i++);"
    L"var done=false;"
    L"try{done=document.execCommand('insertText',false,ch);}catch(e){done=false;}"
    L"if(!done){input.value+=ch;"
    L"try{input.dispatchEvent(new Event('input',{bubbles:true}));}catch(e){}}"
    L"try{input.setSelectionRange(input.value.length,input.value.length);}catch(e){}"
    L"var delay=35+Math.floor(Math.random()*95);"
    L"if(ch==='@'||ch==='.'){delay+=120+Math.floor(Math.random()*180);}"
    L"setTimeout(tick,delay);"
    L"}"
    L"setTimeout(tick,250+Math.floor(Math.random()*350));"
    L"return 'typing';"
    L"})()";

/// Leaves Google's account chooser through "Use another account".
///
/// The chooser normally never appears because both transports start from a
/// fresh browser profile. It still happens when Google sends
/// `prompt=select_account` with an account already named, and continuing as that
/// account is what made every later sign-in look like the previous one. On the
/// ordinary email page there are no account rows and this does nothing.
///
/// The row is located structurally (the last link without a `data-identifier`)
/// rather than by its text, which is translated.
inline constexpr wchar_t kChooseAccountScript[] =
    L"(function(){"
    L"var rows=document.querySelectorAll('[data-identifier]');"
    L"if(!rows||rows.length===0){return 'identifier';}"
    L"var links=document.querySelectorAll('div[role=\"link\"]');"
    L"var addNew=null;"
    L"for(var j=0;j<links.length;j++){"
    L"if(!links[j].hasAttribute('data-identifier')){addNew=links[j];}}"
    L"if(addNew){addNew.click();return 'another';}"
    L"return 'stuck';"
    L"})()";

/// Extract the "token" value from a Growtopia login JSON body. Handles the
/// base64 token, which contains '/' and '+' and no unescaped quote, so a scan
/// between the key and the next quote is exact.
inline std::string extractJsonToken(const std::string& body) {
    const std::string key = "\"token\"";
    const size_t at = body.find(key);
    if (at == std::string::npos) {
        return {};
    }
    const size_t colon = body.find(':', at + key.size());
    if (colon == std::string::npos) {
        return {};
    }
    const size_t openQuote = body.find('"', colon + 1);
    if (openQuote == std::string::npos) {
        return {};
    }
    const size_t closeQuote = body.find('"', openQuote + 1);
    if (closeQuote == std::string::npos) {
        return {};
    }
    std::string token = body.substr(openQuote + 1, closeQuote - openQuote - 1);
    // The JSON escapes '/' as "\/"; undo that and the common escapes so the
    // token goes on the wire as the server minted it.
    std::string out;
    out.reserve(token.size());
    for (size_t i = 0; i < token.size(); ++i) {
        if (token[i] == '\\' && i + 1 < token.size()) {
            out.push_back(token[i + 1]);
            ++i;
        } else {
            out.push_back(token[i]);
        }
    }
    return out;
}

/// Copies a wide string as UTF-8. Kept here so both sign-in transports narrow
/// script results identically.
inline std::string narrow(const std::wstring& wide) {
    if (wide.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), out.data(), size, nullptr, nullptr);
    return out;
}

/// ExecuteScript hands back a JSON-encoded result; when the script returns a
/// string, the value is itself a quoted, escaped JSON string. This returns the
/// string with the outer quotes and escapes removed.
inline std::string decodeScriptResult(const std::wstring& raw) {
    std::string text = narrow(raw);
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
        text = text.substr(1, text.size() - 2);
    }
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\' && i + 1 < text.size()) {
            const char next = text[i + 1];
            switch (next) {
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            default: out.push_back(next); break;
            }
            ++i;
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

/// Minimal JSON string escaping for the CDP payloads above.
inline std::wstring escapeJson(const std::wstring& value) {
    std::wstring out;
    out.reserve(value.size());
    for (wchar_t c : value) {
        switch (c) {
        case L'"':
            out += L"\\\"";
            break;
        case L'\\':
            out += L"\\\\";
            break;
        case L'\n':
            out += L"\\n";
            break;
        case L'\r':
            out += L"\\r";
            break;
        case L'\t':
            out += L"\\t";
            break;
        default:
            out += c;
            break;
        }
    }
    return out;
}

} // namespace zephyr::ui::signin
