/*
 * Config path utility
 *
 * Returns the application data directory for persistent settings.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef CONFIG_PATH_H
#define CONFIG_PATH_H

#include <string>

bool is_portable();

/* Get (and create if needed) the selected application data directory. */
std::string get_config_dir();

#endif /* CONFIG_PATH_H */
