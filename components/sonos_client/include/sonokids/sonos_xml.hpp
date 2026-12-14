#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace sonokids::sonos {

// Minimal, bounded XML reader for Sonos control responses. It rejects DTDs and
// entity declarations, unknown entities, malformed nesting and oversized input.
struct XmlEvent {
    enum class Kind { open, close, text } kind = Kind::text;
    std::string name; // local name, namespace prefix removed
    std::vector<std::pair<std::string, std::string>> attributes;
    std::string text;
    size_t depth = 0; // depth of the element (open/close) or of the enclosing element (text)

    const std::string* attribute(const char* name) const;
};

bool xml_scan(const std::string& xml, size_t limit,
              const std::function<bool(const XmlEvent&)>& visit, std::string& error);

std::string xml_escape(const std::string& text);

enum class SoapParse { response, fault, malformed };

// Extracts the direct text children of <ActionResponse>. On a SOAP fault, the
// UPnP errorCode (if present) is placed in fault_code.
SoapParse soap_response(const std::string& xml, const std::string& action, size_t limit,
                        std::map<std::string, std::string>& values, std::string& fault_code,
                        std::string& error);

std::string soap_envelope(const std::string& service, const std::string& action,
                          const std::vector<std::pair<std::string, std::string>>& arguments);

} // namespace sonokids::sonos
