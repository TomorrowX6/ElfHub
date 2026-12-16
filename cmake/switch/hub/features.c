#include "hub.h"

void hub_register_features(HubApp *app)
{
    hub_register_library_screen(app);
    hub_register_details_screen(app);
    hub_register_settings_screen(app);
    hub_register_local_import(app);
    hub_register_save_manager(app);
    hub_register_webdav(app);
    hub_register_mods(app);
    hub_register_controller_profiles(app);
    hub_register_online(app);
    hub_register_support(app);
    hub_register_update_check(app);
}
