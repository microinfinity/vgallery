/// @file native_file_dialog.cpp
/// @brief Asynchronous native OS image & folder picker via org.freedesktop.portal.FileChooser.

#include "services/native_file_dialog.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

#if defined(VGAL_HAS_DBUS) && VGAL_HAS_DBUS
#include <dbus/dbus.h>
#endif

namespace vgallery {

namespace {

std::atomic<uint64_t> g_token_seq{1};

int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

std::string uriToLocalPath(const std::string& uri) {
    std::string raw = uri;
    constexpr const char* kPrefix = "file://";
    if (raw.rfind(kPrefix, 0) == 0) raw = raw.substr(std::strlen(kPrefix));
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '%' && i + 2 < raw.size()) {
            int hi = hexVal(raw[i + 1]);
            int lo = hexVal(raw[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(raw[i]);
    }
    return out;
}

#if defined(VGAL_HAS_DBUS) && VGAL_HAS_DBUS

void appendDictString(DBusMessageIter* dict, const char* key, const char* value) {
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &value);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

void appendDictBool(DBusMessageIter* dict, const char* key, dbus_bool_t value) {
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &value);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

void appendFilterSpec(DBusMessageIter* filters_arr, const char* label,
                      const std::vector<const char*>& globs) {
    DBusMessageIter fstruct, pat_arr;
    dbus_message_iter_open_container(filters_arr, DBUS_TYPE_STRUCT, nullptr, &fstruct);
    dbus_message_iter_append_basic(&fstruct, DBUS_TYPE_STRING, &label);
    dbus_message_iter_open_container(&fstruct, DBUS_TYPE_ARRAY, "(us)", &pat_arr);
    const dbus_uint32_t glob_type = 0;
    for (const char* pat : globs) {
        DBusMessageIter pstruct;
        dbus_message_iter_open_container(&pat_arr, DBUS_TYPE_STRUCT, nullptr, &pstruct);
        dbus_message_iter_append_basic(&pstruct, DBUS_TYPE_UINT32, &glob_type);
        dbus_message_iter_append_basic(&pstruct, DBUS_TYPE_STRING, &pat);
        dbus_message_iter_close_container(&pat_arr, &pstruct);
    }
    dbus_message_iter_close_container(&fstruct, &pat_arr);
    dbus_message_iter_close_container(filters_arr, &fstruct);
}

void appendImageFilters(DBusMessageIter* dict) {
    DBusMessageIter entry, var, arr;
    const char* key = "filters";
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "a(sa(us))", &var);
    dbus_message_iter_open_container(&var, DBUS_TYPE_ARRAY, "(sa(us))", &arr);
    appendFilterSpec(&arr, "Images", {
        "*.png", "*.PNG", "*.jpg", "*.JPG", "*.jpeg", "*.JPEG", "*.webp", "*.bmp", "*.gif"
    });
    appendFilterSpec(&arr, "All Files", {"*"});
    dbus_message_iter_close_container(&var, &arr);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

bool tryXdgPortalOpen(bool directory_mode, std::vector<std::string>& out_paths) {
    DBusError err;
    dbus_error_init(&err);
    DBusConnection* conn = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
    if (!conn || dbus_error_is_set(&err)) {
        if (dbus_error_is_set(&err)) dbus_error_free(&err);
        if (conn) dbus_connection_unref(conn);
        return false;
    }

    const char* unique_name = dbus_bus_get_unique_name(conn);
    if (!unique_name) {
        dbus_connection_close(conn);
        dbus_connection_unref(conn);
        return false;
    }

    std::string sender = unique_name;
    if (!sender.empty() && sender[0] == ':') sender.erase(0, 1);
    for (char& c : sender) if (c == '.') c = '_';

    const uint64_t seq = g_token_seq.fetch_add(1);
    const std::string token = "vgal_" + std::to_string(static_cast<long>(getpid())) + "_" + std::to_string(seq);
    const std::string expected_path = "/org/freedesktop/portal/desktop/request/" + sender + "/" + token;

    const std::string rule =
        "type='signal',interface='org.freedesktop.portal.Request',member='Response',path='" + expected_path + "'";
    dbus_bus_add_match(conn, rule.c_str(), &err);
    if (dbus_error_is_set(&err)) {
        dbus_error_free(&err);
        dbus_connection_close(conn);
        dbus_connection_unref(conn);
        return false;
    }
    dbus_connection_flush(conn);

    DBusMessage* msg = dbus_message_new_method_call(
        "org.freedesktop.portal.Desktop",
        "/org/freedesktop/portal/desktop",
        "org.freedesktop.portal.FileChooser",
        "OpenFile");
    if (!msg) {
        dbus_connection_close(conn);
        dbus_connection_unref(conn);
        return false;
    }

    const char* parent_win = "";
    const char* title = directory_mode ? "Add Photo Folder" : "Open Photos";
    DBusMessageIter args, opts;
    dbus_message_iter_init_append(msg, &args);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &parent_win);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &title);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &opts);
    appendDictString(&opts, "handle_token", token.c_str());
    if (directory_mode) {
        appendDictBool(&opts, "directory", TRUE);
    } else {
        appendDictBool(&opts, "multiple", TRUE);
        appendImageFilters(&opts);
    }
    dbus_message_iter_close_container(&args, &opts);

    DBusMessage* reply = dbus_connection_send_with_reply_and_block(conn, msg, 5000, &err);
    dbus_message_unref(msg);
    if (!reply || dbus_error_is_set(&err)) {
        if (dbus_error_is_set(&err)) dbus_error_free(&err);
        if (reply) dbus_message_unref(reply);
        dbus_connection_close(conn);
        dbus_connection_unref(conn);
        return false;
    }

    std::string req_path = expected_path;
    const char* req_c = nullptr;
    if (dbus_message_get_args(reply, nullptr, DBUS_TYPE_OBJECT_PATH, &req_c, DBUS_TYPE_INVALID) && req_c) {
        req_path = req_c;
        if (req_path != expected_path) {
            std::string rule2 =
                "type='signal',interface='org.freedesktop.portal.Request',member='Response',path='" + req_path + "'";
            dbus_bus_add_match(conn, rule2.c_str(), nullptr);
            dbus_connection_flush(conn);
        }
    }
    dbus_message_unref(reply);

    bool got_response = false;
    while (!got_response && dbus_connection_read_write(conn, 250)) {
        while (DBusMessage* sig = dbus_connection_pop_message(conn)) {
            if (dbus_message_is_signal(sig, "org.freedesktop.portal.Request", "Response")) {
                const char* p = dbus_message_get_path(sig);
                if (p && req_path == p) {
                    got_response = true;
                    DBusMessageIter it;
                    if (dbus_message_iter_init(sig, &it) &&
                        dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_UINT32) {
                        dbus_uint32_t code = 1;
                        dbus_message_iter_get_basic(&it, &code);
                        if (code == 0 && dbus_message_iter_next(&it) &&
                            dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
                            DBusMessageIter dict_it;
                            dbus_message_iter_recurse(&it, &dict_it);
                            while (dbus_message_iter_get_arg_type(&dict_it) == DBUS_TYPE_DICT_ENTRY) {
                                DBusMessageIter entry_it;
                                dbus_message_iter_recurse(&dict_it, &entry_it);
                                const char* k = nullptr;
                                if (dbus_message_iter_get_arg_type(&entry_it) == DBUS_TYPE_STRING) {
                                    dbus_message_iter_get_basic(&entry_it, &k);
                                    if (k && std::strcmp(k, "uris") == 0 && dbus_message_iter_next(&entry_it) &&
                                        dbus_message_iter_get_arg_type(&entry_it) == DBUS_TYPE_VARIANT) {
                                        DBusMessageIter var_it;
                                        dbus_message_iter_recurse(&entry_it, &var_it);
                                        if (dbus_message_iter_get_arg_type(&var_it) == DBUS_TYPE_ARRAY) {
                                            DBusMessageIter arr_it;
                                            dbus_message_iter_recurse(&var_it, &arr_it);
                                            while (dbus_message_iter_get_arg_type(&arr_it) == DBUS_TYPE_STRING) {
                                                const char* uri = nullptr;
                                                dbus_message_iter_get_basic(&arr_it, &uri);
                                                if (uri && *uri) out_paths.push_back(uriToLocalPath(uri));
                                                dbus_message_iter_next(&arr_it);
                                            }
                                        }
                                    }
                                }
                                dbus_message_iter_next(&dict_it);
                            }
                        }
                    }
                }
            }
            dbus_message_unref(sig);
        }
    }

    dbus_connection_close(conn);
    dbus_connection_unref(conn);
    return got_response;
}

#endif

std::vector<std::string> runCommandSplit(const std::string& cmd, char delim) {
    std::vector<std::string> out;
    FILE* pipe = popen(cmd.c_str(), "r");
    if (!pipe) return out;
    std::string raw;
    char buf[4096];
    while (std::fgets(buf, sizeof(buf), pipe)) raw += buf;
    int status = pclose(pipe);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return {};
    while (!raw.empty() && (raw.back() == '\n' || raw.back() == '\r')) raw.pop_back();
    std::istringstream iss(raw);
    std::string item;
    while (std::getline(iss, item, delim)) {
        while (!item.empty() && (item.back() == '\r' || item.back() == '\n')) item.pop_back();
        if (!item.empty()) out.push_back(std::move(item));
    }
    return out;
}

std::vector<std::string> runFallback(bool directory_mode) {
    if (std::system("command -v zenity >/dev/null 2>&1") == 0) {
        if (directory_mode) {
            return runCommandSplit("zenity --file-selection --directory --title='Add Photo Folder' 2>/dev/null", '\n');
        }
        return runCommandSplit(
            "zenity --file-selection --multiple --separator='|' --title='Open Photos' "
            "--file-filter='Images | *.png *.PNG *.jpg *.JPG *.jpeg *.JPEG *.webp *.bmp *.gif' 2>/dev/null",
            '|');
    }
    if (std::system("command -v kdialog >/dev/null 2>&1") == 0) {
        if (directory_mode) {
            return runCommandSplit("kdialog --getexistingdirectory \"$HOME\" 2>/dev/null", '\n');
        }
        return runCommandSplit(
            "kdialog --getopenfilename --multiple --separate-output \"$HOME\" "
            "'*.png *.jpg *.jpeg *.webp *.bmp *.gif | Images' 2>/dev/null",
            '\n');
    }
    return {};
}

} // namespace

void openImagesDialog(std::function<void(std::vector<std::string>)> on_done) {
    std::thread([cb = std::move(on_done)]() {
        std::vector<std::string> paths;
        bool handled = false;
#if defined(VGAL_HAS_DBUS) && VGAL_HAS_DBUS
        handled = tryXdgPortalOpen(false, paths);
#endif
        if (!handled) paths = runFallback(false);
        if (cb) cb(std::move(paths));
    }).detach();
}

void openFolderDialog(std::function<void(std::string)> on_done) {
    std::thread([cb = std::move(on_done)]() {
        std::vector<std::string> paths;
        bool handled = false;
#if defined(VGAL_HAS_DBUS) && VGAL_HAS_DBUS
        handled = tryXdgPortalOpen(true, paths);
#endif
        if (!handled) paths = runFallback(true);
        if (cb) cb(paths.empty() ? "" : paths.front());
    }).detach();
}

} // namespace vgallery

