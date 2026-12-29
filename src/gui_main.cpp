/**
 * @file gui_main.cpp
 * @brief Entry point for the native GTK3 Linux Face Unlock companion GUI.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "gui_window.hpp"

#include <iostream>
#include <string>
#include <gtk/gtk.h>

static void print_gui_usage(const char* prog_name) {
    std::cout << "Usage: " << prog_name << " [OPTION]\n"
              << "Native GTK3 configuration and enrollment GUI for Linux Face Unlock.\n\n"
              << "Options:\n"
              << "  --config <path>  Specify custom path to config.json\n"
              << "  -v, --version    Show version information\n"
              << "  -h, --help       Display this help message and exit\n";
}

int main(int argc, char* argv[]) {
    std::string config_path;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            print_gui_usage(argv[0]);
            return 0;
        } else if (arg == "-v" || arg == "--version") {
            std::cout << "linux-face-unlock-gui 1.0.0 (GTK3 C++17)\n";
            return 0;
        } else if (arg == "--config") {
            if (i + 1 >= argc) {
                std::cerr << "Option '--config' requires a path argument.\n";
                print_gui_usage(argv[0]);
                return 1;
            }
            config_path = argv[++i];
        } else {
            std::cerr << "Unknown option: " << arg << "\n";
            print_gui_usage(argv[0]);
            return 1;
        }
    }

    gtk_init(&argc, &argv);

    GuiWindow window(config_path);
    window.show();

    gtk_main();
    return 0;
}
