#include <cstdio>
#include <cstring>
#include <memory>
#include "app_main.hh"
#include "clipforge_view.hh"
#include "host.hh"

int app_shell_main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "--help")) {
            std::puts("clipforge-gui: organize, record and curate multi-take audio clips.\n"
                      "Library: $CLIPFORGE_ROOT (default ~/Clipforge). Shipped profiles and templates: $CLIPFORGE_DATA.");
            return 0;
        }
    ClipforgeView app;
    if (!app.create(make_host())) return 1;
    app.run();
    return 0;
}
