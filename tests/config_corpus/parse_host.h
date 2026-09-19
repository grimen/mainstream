/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 *
 * Host wrapper around the unmodified fork parsers.
 * INI:  gst_nvinfer_parse_config_file
 * YAML: gst_nvinfer_parse_config_file_yaml
 */
#ifndef MAINSTREAM_NVINFER_PARSE_HOST_H
#define MAINSTREAM_NVINFER_PARSE_HOST_H

#include <string>

enum class ConfigKind { Ini, Yaml };

struct ParseResult {
    bool ok = false;
    std::string dump;
    std::string error;
};

ParseResult nvinfer_parse_file(const char *path, ConfigKind kind);

/* Convert a DeepStream-style INI nvinfer config to the YAML shape the fork
 * yaml parser expects (`property:` / `class-attrs-*:` maps). */
std::string nvinfer_ini_to_yaml(const std::string &ini_text);

#endif /* MAINSTREAM_NVINFER_PARSE_HOST_H */
