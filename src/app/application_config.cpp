/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */

#include "application_config.h"

#include <cstdlib>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

namespace app {
namespace {

std::string trim(std::string value) {
    const auto is_not_space = [](unsigned char character) {
        return !std::isspace(character);
    };

    value.erase(value.begin(), std::find_if(value.begin(), value.end(), is_not_space));
    value.erase(std::find_if(value.rbegin(), value.rend(), is_not_space).base(), value.end());
    return value;
}

std::string lowercase(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

bool parse_bool(const std::string& value, bool& result) {
    const auto normalized = lowercase(trim(value));
    if (normalized == "yes" || normalized == "true" || normalized == "1") {
        result = true;
        return true;
    }
    if (normalized == "no" || normalized == "false" || normalized == "0") {
        result = false;
        return true;
    }
    return false;
}

bool is_section(const std::string& line, const std::string& expected) {
    const auto normalized = trim(line);
    return normalized.size() >= 2 && normalized.front() == '[' && normalized.back() == ']' &&
           lowercase(trim(normalized.substr(1, normalized.size() - 2))) == expected;
}

bool is_key(const std::string& line, const std::string& expected) {
    const auto separator = line.find('=');
    return separator != std::string::npos &&
           lowercase(trim(line.substr(0, separator))) == expected;
}

} // namespace

bool load_application_config(const std::string& path,
                             ApplicationConfig& config,
                             std::string& error) {
    error.clear();
    std::ifstream input(path);
    if (!input) {
        error = "could not open file";
        return false;
    }

    std::string section;
    std::string line;
    std::size_t line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;
        line = trim(line);
        if (line.empty() || line.front() == '#' || line.front() == ';') {
            continue;
        }

        if (line.front() == '[' && line.back() == ']') {
            section = lowercase(trim(line.substr(1, line.size() - 2)));
            continue;
        }

        const auto separator = line.find('=');
        if (separator == std::string::npos) {
            continue;
        }

        const auto key = lowercase(trim(line.substr(0, separator)));
        const auto value = trim(line.substr(separator + 1));
        if (section == "application" && key == "dark_mode") {
            if (!parse_bool(value, config.dark_mode)) {
                error = "invalid dark_mode value at line " + std::to_string(line_number);
                return false;
            }
        } else if (section == "engine" && key == "host") {
            if (!value.empty()) {
                config.engine_host = value;
            }
        } else if (section == "engine" && key == "port") {
            const int port = std::atoi(value.c_str());
            if (port <= 0 || port > 65535) {
                error = "invalid engine port at line " + std::to_string(line_number);
                return false;
            }
            config.engine_port = port;
        } else if (section == "engine" && key == "playback") {
            const std::string mode = lowercase(value);
            if (mode != "soloist" && mode != "librespot") {
                error = "playback must be soloist or librespot at line " + std::to_string(line_number);
                return false;
            }
            config.playback = mode;
        } else if (section == "engine" && key == "soloist_port") {
            const int port = std::atoi(value.c_str());
            if (port <= 0 || port > 65535) {
                error = "invalid soloist_port at line " + std::to_string(line_number);
                return false;
            }
            config.soloist_port = port;
        } else if (section == "setup" && key == "port") {
            const int port = std::atoi(value.c_str());
            if (port <= 0 || port > 65535) {
                error = "invalid setup port at line " + std::to_string(line_number);
                return false;
            }
            config.setup_port = port;
        } else if (section == "ui" && key == "lyrics") {
            if (!parse_bool(value, config.lyrics)) {
                error = "invalid lyrics value at line " + std::to_string(line_number);
                return false;
            }
        } else if (section == "ui" && key == "album_art") {
            if (!parse_bool(value, config.album_art)) {
                error = "invalid album_art value at line " + std::to_string(line_number);
                return false;
            }
        } else if (section == "playback" && key == "autoplay") {
            const std::string mode = lowercase(value);
            if (mode == "spotify" || mode == "upnext") config.autoplay = mode;
        } else if (section == "audio" && key == "volume_normalization") {
            const std::string level = lowercase(value);
            if (level == "off" || level == "quiet" || level == "normal" || level == "loud" || level == "auto") {
                config.volume_normalization = level;
            }
        } else if (section == "audio" && key == "output") {
            const std::string where = lowercase(value);
            if (where == "auto" || where == "usb" || where == "builtin" || where == "hdmi") config.output = where;
        }
    }

    return true;
}

bool save_application_config(const std::string& path,
                             const ApplicationConfig& config,
                             std::string& error) {
    error.clear();

    const std::filesystem::path config_path(path);
    const auto parent = config_path.parent_path();
    if (!parent.empty()) {
        std::error_code filesystem_error;
        std::filesystem::create_directories(parent, filesystem_error);
        if (filesystem_error) {
            error = "could not create parent directory: " + filesystem_error.message();
            return false;
        }
    }

    std::vector<std::string> lines;
    std::ifstream input(path);
    std::string line;
    while (std::getline(input, line)) {
        lines.push_back(line);
    }

    std::vector<std::string> updated;
    bool in_application_section = false;
    bool found_application_section = false;
    bool wrote_dark_mode = false;
    const std::string dark_mode_line = config.dark_mode ? "dark_mode=yes" : "dark_mode=no";

    for (const auto& current_line : lines) {
        const auto normalized = trim(current_line);
        const bool section_header = normalized.size() >= 2 && normalized.front() == '[' &&
                                    normalized.back() == ']';
        if (section_header) {
            if (in_application_section && !wrote_dark_mode) {
                updated.push_back(dark_mode_line);
                wrote_dark_mode = true;
            }
            in_application_section = is_section(current_line, "application");
            found_application_section = found_application_section || in_application_section;
        }

        if (in_application_section && is_key(current_line, "dark_mode")) {
            if (!wrote_dark_mode) {
                updated.push_back(dark_mode_line);
                wrote_dark_mode = true;
            }
            continue;
        }
        updated.push_back(current_line);
    }

    if (!wrote_dark_mode) {
        if (!updated.empty() && !updated.back().empty()) {
            updated.emplace_back();
        }
        if (!found_application_section) {
            updated.emplace_back("[application]");
        }
        updated.push_back(dark_mode_line);
    }

    std::ofstream output(path, std::ios::trunc);
    if (!output) {
        error = "could not open file for writing";
        return false;
    }
    for (const auto& updated_line : updated) {
        output << updated_line << '\n';
    }
    if (!output) {
        error = "failed while writing file";
        return false;
    }

    return true;
}


bool save_config_value(const std::string& path, const std::string& section, const std::string& key,
                       const std::string& value, std::string& error) {
    error.clear();
    const std::filesystem::path config_path(path);
    if (config_path.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(config_path.parent_path(), ec);
        if (ec) {
            error = "could not create parent directory: " + ec.message();
            return false;
        }
    }
    std::vector<std::string> lines;
    {
        std::ifstream input(path);
        std::string line;
        while (std::getline(input, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(line);
        }
    }
    const std::string wanted = lowercase(section);
    const std::string entry = key + "=" + value;
    std::vector<std::string> updated;
    bool in_section = false, found_section = false, written = false;
    for (const auto& line : lines) {
        const auto t = trim(line);
        const bool header = t.size() >= 2 && t.front() == '[' && t.back() == ']';
        if (header) {
            if (in_section && !written) {
                // Before the blank lines that end the section.
                size_t at = updated.size();
                while (at > 0 && trim(updated[at - 1]).empty()) --at;
                updated.insert(updated.begin() + static_cast<long>(at), entry);
                written = true;
            }
            in_section = is_section(line, wanted);
            found_section = found_section || in_section;
        } else if (in_section && is_key(line, lowercase(key))) {
            if (!written) updated.push_back(entry);
            written = true;
            continue;
        }
        updated.push_back(line);
    }
    if (!written) {
        if (!found_section) {
            if (!updated.empty() && !trim(updated.back()).empty()) updated.emplace_back();
            updated.push_back("[" + wanted + "]");
        }
        updated.push_back(entry);
    }
    const std::string tmp = path + ".tmp";
    {
        std::ofstream output(tmp, std::ios::trunc);
        if (!output) {
            error = "could not open file for writing";
            return false;
        }
        for (const auto& line : updated) output << line << '\n';
        if (!output) {
            error = "failed while writing file";
            return false;
        }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        error = "could not replace the file";
        return false;
    }
    return true;
}

} // namespace app
