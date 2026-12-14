#include "sonokids/sonos_xml.hpp"
#include <cstring>

namespace sonokids::sonos {
namespace {
constexpr size_t max_depth = 32;
constexpr size_t max_attributes = 32;
constexpr size_t max_name = 64;

bool name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_' || c == ':' || c == '.' || c == '-';
}

bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

std::string local(const std::string& name) {
    const auto colon = name.rfind(':');
    return colon == std::string::npos ? name : name.substr(colon + 1);
}

void append_utf8(std::string& out, unsigned value) {
    if (value < 0x80) out += static_cast<char>(value);
    else if (value < 0x800) {
        out += static_cast<char>(0xc0 | (value >> 6));
        out += static_cast<char>(0x80 | (value & 0x3f));
    } else if (value < 0x10000) {
        out += static_cast<char>(0xe0 | (value >> 12));
        out += static_cast<char>(0x80 | ((value >> 6) & 0x3f));
        out += static_cast<char>(0x80 | (value & 0x3f));
    } else {
        out += static_cast<char>(0xf0 | (value >> 18));
        out += static_cast<char>(0x80 | ((value >> 12) & 0x3f));
        out += static_cast<char>(0x80 | ((value >> 6) & 0x3f));
        out += static_cast<char>(0x80 | (value & 0x3f));
    }
}

bool unescape(const char* begin, const char* end, std::string& out, std::string& error) {
    out.clear();
    for (const char* p = begin; p < end; ++p) {
        if (*p != '&') {
            if (static_cast<unsigned char>(*p) < 32 && !space(*p)) {
                error = "XML contains a control character"; return false;
            }
            out += *p;
            continue;
        }
        const char* semi = static_cast<const char*>(std::memchr(p, ';', std::min<size_t>(end - p, 12)));
        if (!semi) { error = "Unterminated XML entity"; return false; }
        const std::string entity(p + 1, semi);
        if (entity == "lt") out += '<';
        else if (entity == "gt") out += '>';
        else if (entity == "amp") out += '&';
        else if (entity == "quot") out += '"';
        else if (entity == "apos") out += '\'';
        else if (entity.size() > 1 && entity[0] == '#') {
            const bool hex = entity[1] == 'x';
            const size_t start = hex ? 2 : 1;
            if (start >= entity.size() || entity.size() - start > 6) {
                error = "Invalid XML character reference"; return false;
            }
            unsigned value = 0;
            for (size_t i = start; i < entity.size(); ++i) {
                const char c = entity[i];
                int digit = c >= '0' && c <= '9' ? c - '0' :
                            hex && c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                            hex && c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                if (digit < 0) { error = "Invalid XML character reference"; return false; }
                value = value * (hex ? 16 : 10) + static_cast<unsigned>(digit);
            }
            if ((value < 32 && value != 9 && value != 10 && value != 13) || value > 0x10ffff ||
                (value >= 0xd800 && value <= 0xdfff) || value == 0xfffe || value == 0xffff) {
                error = "Invalid XML character reference"; return false;
            }
            append_utf8(out, value);
        } else {
            error = "Unsupported XML entity"; return false;
        }
        p = semi;
    }
    return true;
}
} // namespace

const std::string* XmlEvent::attribute(const char* wanted) const {
    for (const auto& [key, value] : attributes)
        if (key == wanted) return &value;
    return nullptr;
}

std::string xml_escape(const std::string& text) {
    std::string result;
    result.reserve(text.size());
    for (char c : text) {
        switch (c) {
            case '&': result += "&amp;"; break;
            case '<': result += "&lt;"; break;
            case '>': result += "&gt;"; break;
            case '"': result += "&quot;"; break;
            case '\'': result += "&apos;"; break;
            default: result += c;
        }
    }
    return result;
}

bool xml_scan(const std::string& xml, size_t limit,
              const std::function<bool(const XmlEvent&)>& visit, std::string& error) {
    error.clear();
    if (xml.size() > limit) { error = "Sonos response is too large"; return false; }
    std::vector<std::string> stack;
    bool root_seen = false;
    const char* p = xml.data();
    const char* const end = p + xml.size();
    auto find = [&](const char* from, const char* token) -> const char* {
        const size_t length = std::strlen(token);
        for (const char* q = from; q + length <= end; ++q)
            if (std::memcmp(q, token, length) == 0) return q;
        return nullptr;
    };
    auto starts = [&](const char* token) {
        const size_t length = std::strlen(token);
        return static_cast<size_t>(end - p) >= length && std::memcmp(p, token, length) == 0;
    };
    XmlEvent event;
    while (p < end) {
        if (*p != '<') {
            const char* next = static_cast<const char*>(std::memchr(p, '<', end - p));
            if (!next) next = end;
            event = {};
            event.kind = XmlEvent::Kind::text;
            event.depth = stack.size();
            if (!unescape(p, next, event.text, error)) return false;
            if (stack.empty()) {
                for (char c : event.text)
                    if (!space(c)) { error = "XML text outside an element"; return false; }
            } else if (!visit(event)) {
                if (error.empty()) error = "Unexpected Sonos response content";
                return false;
            }
            p = next;
            continue;
        }
        if (starts("<?")) {
            const char* close = find(p, "?>");
            if (!close) { error = "Unterminated XML declaration"; return false; }
            p = close + 2;
            continue;
        }
        if (starts("<!--")) {
            const char* close = find(p + 4, "-->");
            if (!close) { error = "Unterminated XML comment"; return false; }
            p = close + 3;
            continue;
        }
        if (starts("<![CDATA[")) {
            const char* close = find(p + 9, "]]>");
            if (!close || stack.empty()) { error = "Invalid XML CDATA section"; return false; }
            event = {};
            event.kind = XmlEvent::Kind::text;
            event.depth = stack.size();
            event.text.assign(p + 9, close);
            if (!visit(event)) {
                if (error.empty()) error = "Unexpected Sonos response content";
                return false;
            }
            p = close + 3;
            continue;
        }
        if (starts("<!")) { error = "XML document type and entity declarations are not accepted"; return false; }
        const bool closing = starts("</");
        p += closing ? 2 : 1;
        const char* name_start = p;
        while (p < end && name_char(*p)) ++p;
        if (p == name_start || static_cast<size_t>(p - name_start) > max_name) {
            error = "Invalid XML element name"; return false;
        }
        const std::string name(name_start, p);
        if (closing) {
            while (p < end && space(*p)) ++p;
            if (p >= end || *p != '>' || stack.empty() || stack.back() != name) {
                error = "Malformed XML nesting"; return false;
            }
            ++p;
            event = {};
            event.kind = XmlEvent::Kind::close;
            event.name = local(name);
            event.depth = stack.size();
            stack.pop_back();
            if (!visit(event)) {
                if (error.empty()) error = "Unexpected Sonos response content";
                return false;
            }
            continue;
        }
        if (stack.empty() && root_seen) { error = "Multiple XML root elements"; return false; }
        event = {};
        event.kind = XmlEvent::Kind::open;
        event.name = local(name);
        bool self_closing = false;
        while (true) {
            const char* before = p;
            while (p < end && space(*p)) ++p;
            if (p >= end) { error = "Unterminated XML element"; return false; }
            if (*p == '>') { ++p; break; }
            if (*p == '/') {
                if (p + 1 >= end || p[1] != '>') { error = "Malformed XML element"; return false; }
                p += 2;
                self_closing = true;
                break;
            }
            if (before == p) { error = "Malformed XML attribute"; return false; }
            const char* attribute_start = p;
            while (p < end && name_char(*p)) ++p;
            if (p == attribute_start || static_cast<size_t>(p - attribute_start) > max_name) {
                error = "Invalid XML attribute name"; return false;
            }
            std::string attribute(attribute_start, p);
            while (p < end && space(*p)) ++p;
            if (p >= end || *p != '=') { error = "Malformed XML attribute"; return false; }
            ++p;
            while (p < end && space(*p)) ++p;
            if (p >= end || (*p != '"' && *p != '\'')) { error = "Malformed XML attribute"; return false; }
            const char quote = *p++;
            const char* value_end = static_cast<const char*>(std::memchr(p, quote, end - p));
            if (!value_end || std::memchr(p, '<', value_end - p)) {
                error = "Malformed XML attribute value"; return false;
            }
            std::string value;
            if (!unescape(p, value_end, value, error)) return false;
            p = value_end + 1;
            if (event.attributes.size() >= max_attributes) {
                error = "Too many XML attributes"; return false;
            }
            event.attributes.emplace_back(local(attribute), std::move(value));
        }
        stack.push_back(name);
        root_seen = true;
        if (stack.size() > max_depth) { error = "XML nesting is too deep"; return false; }
        event.depth = stack.size();
        if (!visit(event)) {
            if (error.empty()) error = "Unexpected Sonos response content";
            return false;
        }
        if (self_closing) {
            XmlEvent close;
            close.kind = XmlEvent::Kind::close;
            close.name = event.name;
            close.depth = stack.size();
            stack.pop_back();
            if (!visit(close)) {
                if (error.empty()) error = "Unexpected Sonos response content";
                return false;
            }
        }
    }
    if (!stack.empty() || !root_seen) { error = "Incomplete XML document"; return false; }
    return true;
}

SoapParse soap_response(const std::string& xml, const std::string& action, size_t limit,
                        std::map<std::string, std::string>& values, std::string& fault_code,
                        std::string& error) {
    values.clear();
    fault_code.clear();
    const std::string response_name = action + "Response";
    size_t response_depth = 0, fault_depth = 0;
    bool response = false, fault = false;
    std::string child, text, code;
    const bool ok = xml_scan(xml, limit, [&](const XmlEvent& event) {
        if (event.kind == XmlEvent::Kind::open) {
            if (event.depth == 3 && event.name == response_name && !response) {
                response = true;
                response_depth = event.depth;
            } else if (event.depth == 3 && event.name == "Fault") {
                fault = true;
                fault_depth = event.depth;
            } else if (response && event.depth == response_depth + 1) {
                if (values.size() >= 16 || values.count(event.name)) return false;
                child = event.name;
                text.clear();
            } else if (response && event.depth > response_depth + 1) {
                return false; // Output arguments are escaped text, never nested markup.
            } else if (fault && event.depth > fault_depth && event.name == "errorCode") {
                code.clear();
                child = "errorCode";
            }
        } else if (event.kind == XmlEvent::Kind::text) {
            if (!child.empty()) (child == "errorCode" ? code : text) += event.text;
        } else {
            if (response && event.depth == response_depth + 1 && event.name == child) {
                values[child] = text;
                child.clear();
            } else if (fault && event.name == "errorCode") {
                fault_code = code;
                child.clear();
            }
        }
        return true;
    }, error);
    if (!ok) {
        values.clear();
        if (error.empty()) error = "Malformed Sonos response";
        return SoapParse::malformed;
    }
    if (fault) return SoapParse::fault;
    if (!response) {
        error = "Sonos response did not contain " + response_name;
        values.clear();
        return SoapParse::malformed;
    }
    return SoapParse::response;
}

std::string soap_envelope(const std::string& service, const std::string& action,
                          const std::vector<std::pair<std::string, std::string>>& arguments) {
    std::string body = "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                       "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\""
                       " s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
                       "<s:Body><u:" + action + " xmlns:u=\"" + service + "\">";
    for (const auto& [name, value] : arguments)
        body += "<" + name + ">" + xml_escape(value) + "</" + name + ">";
    body += "</u:" + action + "></s:Body></s:Envelope>";
    return body;
}

} // namespace sonokids::sonos
