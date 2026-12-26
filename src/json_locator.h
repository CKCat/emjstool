#pragma once
#include <string>

struct SourceSpan {
  size_t startOffset = 0; // UTF-16 code unit offset in text
  size_t endOffset = 0;   // exclusive UTF-16 code unit offset
  bool found = false;
};

/**
 * @brief Locate a JSON Pointer path inside raw UTF-16 JSON/JSON5/JSONL text.
 * @param text Raw document text (UTF-16).
 * @param jsonPointer RFC 6901 JSON Pointer (e.g. "", "/", "/users/0/name").
 * @param isJsonLines When true, the first pointer segment selects a non-empty JSON line index.
 */
SourceSpan LocateJsonPointer(const std::wstring &text,
                             const std::string &jsonPointer,
                             bool isJsonLines = false);
