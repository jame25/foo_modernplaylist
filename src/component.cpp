#include <SDK/foobar2000.h>
#include <columns_ui-sdk/ui_extension.h>

#define MP_STR_HELPER(x) #x
#define MP_STR(x) MP_STR_HELPER(x)

DECLARE_COMPONENT_VERSION("Modern Playlist", "1.0.4",
    "Modern Playlist v1.0.4\n"
    "Author: jame25\n\n"
    "A customizable playlist manager with tabs, search, drag and drop, ratings, and artwork. Supports Default UI and Columns UI.\n\n"
    "foobar2000 SDK: " MP_STR(FOOBAR2000_SDK_VERSION) "\n"
    "Columns UI SDK: " UI_EXTENSION_VERSION);
VALIDATE_COMPONENT_FILENAME("foo_modernplaylist.dll");
