#pragma once
#include <string>

enum class UploadKind { None, Image, Document };
UploadKind upload_kind(const std::string &path);
// Reads the text of a document. Returns "" with `error` if it cannot.
std::string read_document(const std::string &path, std::string &error, size_t epub_limit = 200000);
// The file named in a chat message that asks to upload one, or "".
std::string upload_request(const std::string &text);
// Opens a file chooser for an image or document.
std::string pick_upload();
// A local path from a file:// URI, or "".
std::string uri_path(const std::string &uri);
// Extracts the top-level files of a zip archive into `dir`. Returns "" or an error.
std::string unzip_flat(const std::string &zip, const std::string &dir);
