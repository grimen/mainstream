/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Link stub for nvds_yml_parser symbols referenced by unmodified
 * deepstream-test1. Header is includes/nvds_yml_parser.h (frozen).
 * Only the four functions the app calls.
 */
#include "nvds_yml_parser.h"

NvDsYamlParserStatus nvds_parse_file_source(GstElement *element, gchar *cfg_file_path,
                                            const char *group)
{
    (void)element;
    (void)cfg_file_path;
    (void)group;
    return NVDS_YAML_PARSER_SUCCESS;
}

NvDsYamlParserStatus nvds_parse_streammux(GstElement *element, gchar *cfg_file_path,
                                          const char *group)
{
    (void)element;
    (void)cfg_file_path;
    (void)group;
    return NVDS_YAML_PARSER_SUCCESS;
}

NvDsYamlParserStatus nvds_parse_gie(GstElement *element, gchar *cfg_file_path, const char *group)
{
    (void)element;
    (void)cfg_file_path;
    (void)group;
    return NVDS_YAML_PARSER_SUCCESS;
}

NvDsYamlParserStatus nvds_parse_gie_type(NvDsGieType *gie_type, gchar *cfg_file_path,
                                         const char *group)
{
    (void)gie_type;
    (void)cfg_file_path;
    (void)group;
    return NVDS_YAML_PARSER_SUCCESS;
}
