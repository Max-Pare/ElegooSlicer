#include <catch2/catch_all.hpp>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>

#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Utils.hpp"

using namespace Slic3r;

namespace {

namespace fs = boost::filesystem;

struct TempPresetDir {
    fs::path path;

    TempPresetDir()
    {
        path = fs::temp_directory_path() / fs::unique_path("orcaslicer-preset-%%%%-%%%%-%%%%");
        fs::create_directories(path);
    }

    ~TempPresetDir()
    {
        boost::system::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write_print_preset(const DynamicPrintConfig &default_config, const fs::path &file, const std::string &name, const std::string &inherits = {})
{
    DynamicPrintConfig config(default_config);
    config.option<ConfigOptionString>("print_settings_id", true)->value = name;
    config.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = inherits;

    fs::create_directories(file.parent_path());
    config.save_to_json(file.string(), name, "User", "1.0.0");
}

// Write a preset json carrying a name and an "inherits" value, using the given collection's
// default config so it loads back into that collection. Works for any preset type.
void write_preset_with_inherits(const DynamicPrintConfig &default_config, const fs::path &file,
                                const std::string &name, const std::string &inherits)
{
    DynamicPrintConfig config(default_config);
    config.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = inherits;

    fs::create_directories(file.parent_path());
    config.save_to_json(file.string(), name, "User", "1.0.0");
}

// Add an in-memory preset (no file) with the given inherits value (empty => root preset).
Preset &add_inmemory_preset(PresetCollection &coll, const std::string &name, const std::string &inherits = {})
{
    DynamicPrintConfig config(coll.default_preset().config);
    config.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = inherits;
    return coll.load_preset(std::string(), name, config, /*select=*/false);
}

// Mark an already-loaded preset as renamed from one or more former names.
void set_renamed_from(PresetCollection &coll, const std::string &preset_name, std::vector<std::string> old_names)
{
    for (auto it = coll.begin(); it != coll.end(); ++it)
        if (it->name == preset_name)
            it->renamed_from = std::move(old_names);
}

// A standalone print preset collection that exposes the protected rename-map builder, so a
// renamed_from scenario can be set up without the full system-profile load pipeline.
// (PresetCollection is non-copyable - it holds a mutex - so it is constructed directly with
// the same type/keys/defaults PresetBundle uses for its print collection.)
struct RenameTestCollection : public PresetCollection
{
    RenameTestCollection()
        : PresetCollection(Preset::TYPE_PRINT, Preset::print_options(),
                           static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()))
    {}
    using PresetCollection::update_map_system_profile_renamed;
};

} // namespace

TEST_CASE("Preset identity is canonicalized from load path", "[Preset][Identity]")
{
    TempPresetDir              temp_dir;
    PresetBundle               bundle;
    PresetsConfigSubstitutions substitutions;

    write_print_preset(bundle.prints.default_preset().config, temp_dir.path / PRESET_PRINT_NAME / "User.json", "User");
    write_print_preset(bundle.prints.default_preset().config, temp_dir.path / PRESET_LOCAL_DIR / "bundle-1" / PRESET_PRINT_NAME / "LocalBundle.json", "LocalBundle");
    write_print_preset(bundle.prints.default_preset().config, temp_dir.path / PRESET_SUBSCRIBED_DIR / "remote-1" / PRESET_PRINT_NAME / "Subscribed.json", "Subscribed");

    bundle.prints.load_presets(temp_dir.path.string(), PRESET_PRINT_NAME, substitutions, ForwardCompatibilitySubstitutionRule::Disable);
    bundle.prints.load_presets((temp_dir.path / PRESET_LOCAL_DIR / "bundle-1").string(), PRESET_PRINT_NAME, substitutions, ForwardCompatibilitySubstitutionRule::Disable);
    bundle.prints.load_presets((temp_dir.path / PRESET_SUBSCRIBED_DIR / "remote-1").string(), PRESET_PRINT_NAME, substitutions, ForwardCompatibilitySubstitutionRule::Disable);

    const Preset *root_user = bundle.prints.find_preset("User");
    REQUIRE(root_user != nullptr);
    CHECK(root_user->name == "User");
    CHECK_FALSE(root_user->is_from_bundle());

    const Preset *local_bundle = bundle.prints.find_preset("_local/bundle-1/LocalBundle");
    REQUIRE(local_bundle != nullptr);
    CHECK(local_bundle->name == "_local/bundle-1/LocalBundle");
    CHECK(local_bundle->is_from_bundle());

    const Preset *subscribed = bundle.prints.find_preset("_subscribed/remote-1/Subscribed");
    REQUIRE(subscribed != nullptr);
    CHECK(subscribed->name == "_subscribed/remote-1/Subscribed");
    CHECK(subscribed->is_from_bundle());
}

TEST_CASE("Legacy bundle import without bundle metadata stays in the user preset directory", "[Preset][Identity]")
{
    TempPresetDir temp_dir;
    PresetBundle  bundle;

    PresetsConfigSubstitutions substitutions;
    std::vector<std::string>   result;
    int                        overwrite = 0;
    std::string                file      = (temp_dir.path / "legacy-bundle" / "Imported.json").string();
    const fs::path             user_root = temp_dir.path / "user";

    write_print_preset(bundle.prints.default_preset().config, file, "Imported");
    fs::create_directories(user_root);
    bundle.prints.update_user_presets_directory(user_root.string(), PRESET_PRINT_NAME);

    REQUIRE(bundle.import_json_presets(
        substitutions,
        file,
        [](std::string const &) { return 1; },
        ForwardCompatibilitySubstitutionRule::Disable,
        overwrite,
        result));

    const Preset *imported = bundle.prints.find_preset("Imported");
    REQUIRE(imported != nullptr);
    CHECK(imported->name == "Imported");
    CHECK(imported->bundle_id.empty());
    CHECK_FALSE(imported->is_from_bundle());
    // Detached user presets (no inherits) are saved in the "base" subfolder of the user preset root.
    CHECK(fs::equivalent(fs::path(imported->file).parent_path().parent_path(), user_root / PRESET_PRINT_NAME));
}

TEST_CASE("Current vendor type tolerates missing printer model", "[Preset][Bundle]")
{
    PresetBundle bundle;

    VendorProfile orca_vendor("ORCA");
    VendorProfile::PrinterModel model;
    model.name = "Orca Test";
    orca_vendor.models.emplace_back(model);
    bundle.vendors.emplace("ORCA", std::move(orca_vendor));

    bundle.printers.get_edited_preset().config.erase("printer_model");

    CHECK(bundle.get_current_vendor_type() == VendorType::Unknown);
}

TEST_CASE("Printer extruder count tolerates missing nozzle diameter", "[Preset][Bundle]")
{
    PresetBundle bundle;
    DynamicPrintConfig& config = bundle.printers.get_edited_preset().config;

    config.erase("nozzle_diameter");
    CHECK(bundle.get_printer_extruder_count() == 1);

    config.set_key_value("nozzle_diameter", new ConfigOptionFloats());
    CHECK(bundle.get_printer_extruder_count() == 1);

    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({ 0.4, 0.6 }));
    CHECK(bundle.get_printer_extruder_count() == 2);
}

TEST_CASE("find_preset resolves a system preset's renamed_from", "[Preset][Rename]")
{
    RenameTestCollection coll;

    // "New Process" is the current preset; it was renamed from "Old Process".
    add_inmemory_preset(coll, "New Process");
    set_renamed_from(coll, "New Process", { "Old Process" });
    coll.update_map_system_profile_renamed();

    // The rename map knows the old name...
    const std::string *renamed = coll.get_preset_name_renamed("Old Process");
    REQUIRE(renamed != nullptr);
    CHECK(*renamed == "New Process");

    // ...and plain find_preset() now follows it (the core of this PR; previously this
    // resolution lived only in find_preset2 and a few call sites).
    const Preset *resolved = coll.find_preset("Old Process");
    REQUIRE(resolved != nullptr);
    CHECK(resolved->name == "New Process");

    // A genuinely unknown name still returns null (no spurious match).
    CHECK(coll.find_preset("Totally Unknown") == nullptr);

    // A child that still inherits the OLD name resolves through the runtime walker,
    // which uses plain find_preset().
    Preset       &child  = add_inmemory_preset(coll, "Child Process", "Old Process");
    const Preset *parent = coll.get_preset_parent(child);
    REQUIRE(parent != nullptr);
    CHECK(parent->name == "New Process");
}

TEST_CASE("find_preset resolves a preset renamed more than once", "[Preset][Rename]")
{
    RenameTestCollection coll;

    // "New Process" was renamed twice, so it carries both former names in renamed_from.
    add_inmemory_preset(coll, "New Process");
    set_renamed_from(coll, "New Process", { "Original Process", "Old Process" });
    coll.update_map_system_profile_renamed();

    // Each historical name resolves to the current preset.
    for (const char *old_name : { "Original Process", "Old Process" }) {
        INFO("resolving old name: " << old_name);
        const std::string *renamed = coll.get_preset_name_renamed(old_name);
        REQUIRE(renamed != nullptr);
        CHECK(*renamed == "New Process");

        const Preset *resolved = coll.find_preset(old_name);
        REQUIRE(resolved != nullptr);
        CHECK(resolved->name == "New Process");
    }

    // A child inheriting either former name resolves through the runtime walker.
    Preset &child = add_inmemory_preset(coll, "Child Process", "Original Process");
    REQUIRE(coll.get_preset_parent(child) != nullptr);
    CHECK(coll.get_preset_parent(child)->name == "New Process");
}

TEST_CASE("find_preset2 auto-matches removed Generic vendor profiles to the library", "[Preset][Rename]")
{
    PresetBundle bundle;

    // The OrcaFilamentLibrary replacement that removed empty "<vendor> Generic" profiles map to.
    add_inmemory_preset(bundle.filaments, "Generic PLA @System");

    // Plain lookups do NOT fuzzy-match a removed vendor profile.
    CHECK(bundle.filaments.find_preset("Voron Generic PLA") == nullptr);
    CHECK(bundle.filaments.find_preset2("Voron Generic PLA", /*auto_match=*/false) == nullptr);

    // With auto_match, the removed "Voron Generic PLA" resolves to "Generic PLA @System".
    const Preset *matched = bundle.filaments.find_preset2("Voron Generic PLA", /*auto_match=*/true);
    REQUIRE(matched != nullptr);
    CHECK(matched->name == "Generic PLA @System");

    // No library preset exists for an unrelated material => still no match.
    CHECK(bundle.filaments.find_preset2("BrandX Generic PETG", /*auto_match=*/true) == nullptr);
}

TEST_CASE("Renamed parent is normalized into a loaded preset's inherits", "[Preset][Rename]")
{
    TempPresetDir        temp_dir;
    RenameTestCollection coll;

    // Current parent, renamed from "Old Process".
    add_inmemory_preset(coll, "New Process");
    set_renamed_from(coll, "New Process", { "Old Process" });
    coll.update_map_system_profile_renamed();

    // A user preset on disk that still inherits the OLD name.
    write_preset_with_inherits(coll.default_preset().config,
                               temp_dir.path / PRESET_PRINT_NAME / "Child.json", "Child", "Old Process");

    PresetsConfigSubstitutions substitutions;
    coll.load_presets(temp_dir.path.string(), PRESET_PRINT_NAME, substitutions,
                      ForwardCompatibilitySubstitutionRule::Disable);

    const Preset *child = coll.find_preset("Child");
    REQUIRE(child != nullptr);
    // The dangling "Old Process" was rewritten to the resolved parent name at load time,
    // so the runtime walker (plain find_preset) can resolve the chain.
    CHECK(child->inherits() == "New Process");
    REQUIRE(coll.get_preset_parent(*child) != nullptr);
    CHECK(coll.get_preset_parent(*child)->name == "New Process");
}

TEST_CASE("Removed Generic parent is normalized into a loaded filament's inherits", "[Preset][Rename]")
{
    TempPresetDir temp_dir;
    PresetBundle  bundle;

    add_inmemory_preset(bundle.filaments, "Generic PLA @System");

    // A user filament that still inherits a removed "<vendor> Generic PLA" profile.
    write_preset_with_inherits(bundle.filaments.default_preset().config,
                               temp_dir.path / PRESET_FILAMENT_NAME / "MyPLA.json", "MyPLA", "Voron Generic PLA");

    PresetsConfigSubstitutions substitutions;
    bundle.filaments.load_presets(temp_dir.path.string(), PRESET_FILAMENT_NAME, substitutions,
                                  ForwardCompatibilitySubstitutionRule::Disable);

    const Preset *child = bundle.filaments.find_preset("MyPLA");
    REQUIRE(child != nullptr);
    CHECK(child->inherits() == "Generic PLA @System");
    REQUIRE(bundle.filaments.get_preset_parent(*child) != nullptr);
    CHECK(bundle.filaments.get_preset_parent(*child)->name == "Generic PLA @System");
}

namespace {

// A live reference to a preset's compatible_printers / compatible_prints list. Fetches the *stored*
// preset (real=true) so writes and reads hit the same object; creates the option if absent.
std::vector<std::string> &compatible_list(PresetCollection &coll, const std::string &preset_name, const char *field_key)
{
    Preset *preset = coll.find_preset(preset_name, /*first_visible_if_not_found=*/false, /*real=*/true);
    REQUIRE(preset != nullptr);
    return preset->config.option<ConfigOptionStrings>(field_key, true)->values;
}

} // namespace

TEST_CASE("Renamed printer/process names are normalized into compatible lists on load", "[Preset][Rename]")
{
    PresetBundle bundle;

    // Current printer + process, each renamed from an older name.
    add_inmemory_preset(bundle.printers, "New Printer");
    set_renamed_from(bundle.printers, "New Printer", { "Old Printer" });
    add_inmemory_preset(bundle.prints, "New Process");
    set_renamed_from(bundle.prints, "New Process", { "Old Process" });

    // A user process still compatible with the OLD printer name.
    add_inmemory_preset(bundle.prints, "My Process");
    compatible_list(bundle.prints, "My Process", "compatible_printers") = { "Old Printer" };

    // A user filament referencing the OLD printer AND OLD process names, plus an unknown printer.
    add_inmemory_preset(bundle.filaments, "My Filament");
    compatible_list(bundle.filaments, "My Filament", "compatible_printers") = { "Old Printer", "Unknown Printer" };
    compatible_list(bundle.filaments, "My Filament", "compatible_prints")   = { "Old Process" };

    // Build the rename maps (done during system load in the real pipeline), then normalize.
    AppConfig app_config;
    bundle.load_installed_printers(app_config); // rebuilds every collection's rename map
    bundle.normalize_compatible_presets();

    // The stale printer name in a process' compatible_printers is rewritten to the current name.
    CHECK(compatible_list(bundle.prints, "My Process", "compatible_printers") == std::vector<std::string>{ "New Printer" });

    // The stale process name in a filament's compatible_prints is rewritten (this field has no
    // runtime rename fallback, so load-time normalization is the only fix).
    CHECK(compatible_list(bundle.filaments, "My Filament", "compatible_prints") == std::vector<std::string>{ "New Process" });

    // The renamed printer is rewritten while the unknown/deleted name is preserved as-is.
    CHECK(compatible_list(bundle.filaments, "My Filament", "compatible_printers") ==
          (std::vector<std::string>{ "New Printer", "Unknown Printer" }));

    // Normalizing rewrites config in place without flagging the preset dirty.
    CHECK_FALSE(bundle.prints.find_preset("My Process", false, true)->is_dirty);

    // A system preset that already references the current name is left untouched (idempotent no-op).
    bundle.normalize_compatible_presets();
    CHECK(compatible_list(bundle.prints, "My Process", "compatible_printers") == std::vector<std::string>{ "New Printer" });
}

TEST_CASE("Renamed names are normalized into a SYSTEM preset's compatible lists", "[Preset][Rename]")
{
    PresetBundle bundle;

    // Current printer + process, each renamed from an older name.
    add_inmemory_preset(bundle.printers, "New Printer");
    set_renamed_from(bundle.printers, "New Printer", { "Old Printer" });
    add_inmemory_preset(bundle.prints, "New Process");
    set_renamed_from(bundle.prints, "New Process", { "Old Process" });

    // A *system* (vendor) filament whose own compatible lists still reference the OLD names. A vendor
    // profile can point at a sibling preset that was later renamed, so system presets must be
    // normalized too (they are skipped by neither collection walk).
    add_inmemory_preset(bundle.filaments, "System Filament").is_system = true;
    compatible_list(bundle.filaments, "System Filament", "compatible_printers") = { "Old Printer" };
    compatible_list(bundle.filaments, "System Filament", "compatible_prints")   = { "Old Process" };

    AppConfig app_config;
    bundle.load_installed_printers(app_config); // build the rename maps
    bundle.normalize_compatible_presets();

    // The stale references in the system preset are rewritten to the current names.
    CHECK(compatible_list(bundle.filaments, "System Filament", "compatible_printers") ==
          std::vector<std::string>{ "New Printer" });
    CHECK(compatible_list(bundle.filaments, "System Filament", "compatible_prints") ==
          std::vector<std::string>{ "New Process" });

    // The rewrite does not flag the system preset dirty, and is idempotent.
    CHECK_FALSE(bundle.filaments.find_preset("System Filament", false, true)->is_dirty);
    bundle.normalize_compatible_presets();
    CHECK(compatible_list(bundle.filaments, "System Filament", "compatible_printers") ==
          std::vector<std::string>{ "New Printer" });
}

TEST_CASE("compatible_prints on SLA materials resolves against sla_prints, not prints", "[Preset][Rename]")
{
    PresetBundle bundle;

    // A renamed SLA process, and a same-named FFF process that must NOT be picked up: resolving the
    // SLA material's compatible_prints against `prints` would wrongly rewrite to "Wrong FFF Process".
    add_inmemory_preset(bundle.sla_prints, "New SLA Process");
    set_renamed_from(bundle.sla_prints, "New SLA Process", { "Old SLA Process" });
    add_inmemory_preset(bundle.prints, "Wrong FFF Process");
    set_renamed_from(bundle.prints, "Wrong FFF Process", { "Old SLA Process" });

    add_inmemory_preset(bundle.sla_materials, "My SLA Material");
    compatible_list(bundle.sla_materials, "My SLA Material", "compatible_prints") = { "Old SLA Process" };

    AppConfig app_config;
    bundle.load_installed_printers(app_config);
    bundle.normalize_compatible_presets();

    CHECK(compatible_list(bundle.sla_materials, "My SLA Material", "compatible_prints") ==
          std::vector<std::string>{ "New SLA Process" });
}

TEST_CASE("Profile validator flags dangling and renamed preset references", "[Preset][Validate]")
{
    PresetBundle bundle;

    // Current printers: a real one, and a renamed one (its old name resolves via renamed_from).
    add_inmemory_preset(bundle.printers, "Real Printer");
    add_inmemory_preset(bundle.printers, "New Printer");
    set_renamed_from(bundle.printers, "New Printer", { "Old Printer" });

    // A real process, referenced from a filament's compatible_prints.
    add_inmemory_preset(bundle.prints, "Real Process").is_system = true;

    // A fully valid system filament: references only current names.
    add_inmemory_preset(bundle.filaments, "Good Filament").is_system = true;
    compatible_list(bundle.filaments, "Good Filament", "compatible_printers") = { "Real Printer" };
    compatible_list(bundle.filaments, "Good Filament", "compatible_prints")   = { "Real Process" };

    AppConfig app_config;
    bundle.load_installed_printers(app_config); // build the rename maps

    // With only valid references, the validator is clean.
    CHECK_FALSE(bundle.check_preset_references());

    SECTION("deleted compatible_printers is flagged") {
        add_inmemory_preset(bundle.filaments, "Ghost Ref Filament").is_system = true;
        compatible_list(bundle.filaments, "Ghost Ref Filament", "compatible_printers") = { "Ghost Printer" };
        CHECK(bundle.check_preset_references());
    }

    SECTION("renamed compatible_printers (old name) is flagged") {
        add_inmemory_preset(bundle.filaments, "Old Ref Filament").is_system = true;
        compatible_list(bundle.filaments, "Old Ref Filament", "compatible_printers") = { "Old Printer" };
        CHECK(bundle.check_preset_references());
    }

    SECTION("deleted compatible_prints is flagged") {
        add_inmemory_preset(bundle.filaments, "Bad Process Ref").is_system = true;
        compatible_list(bundle.filaments, "Bad Process Ref", "compatible_prints") = { "Ghost Process" };
        CHECK(bundle.check_preset_references());
    }

    SECTION("deleted inherits parent is flagged") {
        add_inmemory_preset(bundle.filaments, "Orphan Filament", "Ghost Parent").is_system = true;
        CHECK(bundle.check_preset_references());
    }

    SECTION("non-system preset with a dangling reference is ignored") {
        add_inmemory_preset(bundle.filaments, "User Filament"); // is_system stays false
        compatible_list(bundle.filaments, "User Filament", "compatible_printers") = { "Ghost Printer" };
        CHECK_FALSE(bundle.check_preset_references());
    }
}


namespace {

void write_text(const fs::path &file, const std::string &text)
{
    fs::create_directories(file.parent_path());
    save_string_file(file, text);
}

std::string read_text(const fs::path &file)
{
    std::string text;
    load_string_file(file, text);
    return text;
}

} // namespace

TEST_CASE("Installing a vendor bundle replaces all of its files or none", "[Preset][Install]")
{
    TempPresetDir dir;
    const fs::path source = dir.path / "resources";
    const fs::path target = dir.path / "system";

    write_text(source / "Vendor.json", R"({"version": "2"})");
    write_text(source / "Vendor" / "machine" / "a.json", "new a");
    write_text(source / "Vendor" / "machine" / "cover.png", "image");
    write_text(target / "Vendor.json", R"({"version": "1"})");
    write_text(target / "Vendor" / "machine" / "a.json", "old a");
    write_text(target / "Vendor" / "machine" / "b.json", "old b");

    const auto skip_png = [](const std::string name) { return boost::iends_with(name, ".png"); };
    std::vector<InstallItem> items { { source / "Vendor.json", target / "Vendor.json" },
                                     { source / "Vendor", target / "Vendor", true, skip_png } };

    const auto require_old_files = [&target]() {
        REQUIRE(read_text(target / "Vendor.json") == R"({"version": "1"})");
        REQUIRE(read_text(target / "Vendor" / "machine" / "a.json") == "old a");
        REQUIRE(read_text(target / "Vendor" / "machine" / "b.json") == "old b");
    };
    // Nothing but the vendor's .json and folder may be left, that is no temporary folders.
    const auto count_entries = [&target]() { return std::distance(fs::directory_iterator(target), fs::directory_iterator()); };

    std::string error;

    SECTION("all files are replaced") {
        REQUIRE(install_all_or_nothing(items, error));
        REQUIRE(error.empty());
        REQUIRE(read_text(target / "Vendor.json") == R"({"version": "2"})");
        REQUIRE(read_text(target / "Vendor" / "machine" / "a.json") == "new a");
        REQUIRE_FALSE(fs::exists(target / "Vendor" / "machine" / "b.json"));
        REQUIRE_FALSE(fs::exists(target / "Vendor" / "machine" / "cover.png"));
        REQUIRE(count_entries() == 2);
    }

    SECTION("a first installation creates the target folder") {
        fs::remove_all(target);
        REQUIRE(install_all_or_nothing(items, error));
        REQUIRE(read_text(target / "Vendor" / "machine" / "a.json") == "new a");
        REQUIRE(count_entries() == 2);
    }

    SECTION("a missing source changes nothing") {
        fs::remove_all(source / "Vendor");
        REQUIRE_FALSE(install_all_or_nothing(items, error));
        REQUIRE_FALSE(error.empty());
        require_old_files();
        REQUIRE(count_entries() == 2);
    }

#ifndef _WIN32
    SECTION("a file that fails in the middle of copying a folder changes nothing") {
        fs::create_symlink(source / "does-not-exist", source / "Vendor" / "machine" / "broken.json");
        REQUIRE_FALSE(install_all_or_nothing(items, error));
        REQUIRE_FALSE(error.empty());
        require_old_files();
        REQUIRE(count_entries() == 2);
    }
#endif

    SECTION("a truncated .json changes nothing") {
        write_text(source / "Vendor.json", R"({"version": )");
        REQUIRE_FALSE(install_all_or_nothing(items, error));
        REQUIRE_FALSE(error.empty());
        require_old_files();
        REQUIRE(count_entries() == 2);
    }

    SECTION("a failure while swapping the files in restores the previous ones") {
        // The second folder cannot be renamed over the first one, which is already in place by then.
        items.push_back({ source / "Vendor", target / "Vendor", true, skip_png });
        REQUIRE_FALSE(install_all_or_nothing(items, error));
        REQUIRE_FALSE(error.empty());
        require_old_files();
        REQUIRE(count_entries() == 2);
    }
}

TEST_CASE("Preset files are loaded together with their parents", "[Preset][Inherits]")
{
    TempPresetDir dir;
    const fs::path profiles = dir.path / PRESET_PROFILES_DIR;

    write_text(profiles / "Vendor.json", R"({
        "name": "Vendor", "version": "1.0.0.0",
        "process_list": [
            { "name": "common", "sub_path": "process/common.json" },
            { "name": "0.20mm", "sub_path": "process/0.20mm.json" },
            { "name": "loop", "sub_path": "process/loop.json" } ],
        "filament_list": [
            { "name": "filament_common", "sub_path": "filament/filament_common.json" },
            { "name": "PETG @base", "sub_path": "filament/PETG @base.json" },
            { "name": "PETG-CF", "sub_path": "filament/PETG-CF.json" } ] })");
    write_text(profiles / "Vendor" / "process" / "common.json", R"({ "type": "process", "name": "common", "from": "system",
        "instantiation": "false", "layer_height": "0.3", "wall_loops": "4" })");
    write_text(profiles / "Vendor" / "process" / "0.20mm.json", R"({ "type": "process", "name": "0.20mm", "from": "system",
        "instantiation": "true", "inherits": "common", "layer_height": "0.2" })");
    write_text(profiles / "Vendor" / "process" / "loop.json", R"({ "type": "process", "name": "loop", "from": "system",
        "instantiation": "true", "inherits": "loop", "layer_height": "0.1" })");
    write_text(profiles / "Vendor" / "filament" / "filament_common.json", R"({ "type": "filament", "name": "filament_common",
        "from": "system", "instantiation": "false", "filament_diameter": ["9.99"] })");
    write_text(profiles / "Vendor" / "filament" / "PETG @base.json", R"({ "type": "filament", "name": "PETG @base", "from": "system",
        "instantiation": "false", "inherits": "library_pet", "filament_id": "ID1", "filament_density": ["1.26"] })");
    write_text(profiles / "Vendor" / "filament" / "PETG-CF.json", R"({ "type": "filament", "name": "PETG-CF", "from": "system",
        "instantiation": "true", "inherits": "PETG @base", "filament_flow_ratio": ["0.95"] })");
    // The library uses the same name for one of its presets as the vendor.
    write_text(profiles / "OrcaFilamentLibrary.json", R"({ "name": "OrcaFilamentLibrary", "version": "1.0.0.0", "filament_list": [
            { "name": "filament_common", "sub_path": "filament/filament_common.json" },
            { "name": "library_pet", "sub_path": "filament/library_pet.json" } ] })");
    write_text(profiles / "OrcaFilamentLibrary" / "filament" / "filament_common.json", R"({ "type": "filament",
        "name": "filament_common", "from": "system", "instantiation": "false", "filament_diameter": ["1.75"] })");
    write_text(profiles / "OrcaFilamentLibrary" / "filament" / "library_pet.json", R"({ "type": "filament", "name": "library_pet",
        "from": "system", "instantiation": "false", "inherits": "filament_common", "filament_type": ["PETG"], "filament_density": ["1.27"] })");

    DynamicPrintConfig                 config;
    std::map<std::string, std::string> key_values;
    std::string                        reason, missing_parent;
    const auto load = [&](const fs::path &file) {
        PresetBundle::load_config_with_parents(file.string(), ForwardCompatibilitySubstitutionRule::Enable, config, key_values, reason, missing_parent);
        REQUIRE(reason.empty());
    };

    SECTION("a system preset takes what it does not set from its parent") {
        load(profiles / "Vendor" / "process" / "0.20mm.json");
        REQUIRE(missing_parent.empty());
        REQUIRE(config.opt_float("layer_height") == Catch::Approx(0.2));
        REQUIRE(config.opt_int("wall_loops") == 4);
        REQUIRE(config.opt_string("inherits") == "common");
        REQUIRE(key_values["name"] == "0.20mm");
    }

    SECTION("parents may be in the filament library, where names refer to its own presets") {
        load(profiles / "Vendor" / "filament" / "PETG-CF.json");
        REQUIRE(missing_parent.empty());
        REQUIRE(config.option<ConfigOptionStrings>("filament_type")->values == std::vector<std::string>{ "PETG" });
        REQUIRE(config.option<ConfigOptionFloats>("filament_diameter")->values == std::vector<double>{ 1.75 });
        REQUIRE(config.option<ConfigOptionFloats>("filament_density")->values == std::vector<double>{ 1.26 });
        REQUIRE(config.option<ConfigOptionFloats>("filament_flow_ratio")->get_at(0) == Catch::Approx(0.95));
        REQUIRE(key_values["filament_id"] == "ID1");
        REQUIRE(key_values["name"] == "PETG-CF");
    }

    SECTION("a user preset outside of the vendor folders finds its parent in the bundled profiles") {
        const std::string old_resources_dir = resources_dir();
        set_resources_dir(dir.path.string());
        const fs::path user_file = dir.path / "elsewhere" / "mine.json";
        write_text(user_file, R"({ "type": "process", "name": "mine", "from": "User", "inherits": "0.20mm", "wall_loops": "5" })");
        load(user_file);
        set_resources_dir(old_resources_dir);

        REQUIRE(missing_parent.empty());
        REQUIRE(config.opt_float("layer_height") == Catch::Approx(0.2));
        REQUIRE(config.opt_int("wall_loops") == 5);
        REQUIRE(config.opt_string("inherits") == "0.20mm");
    }

    SECTION("a missing parent is reported, and the values of the file are kept") {
        write_text(profiles / "Vendor" / "process" / "orphan.json", R"({ "type": "process", "name": "orphan", "from": "system",
            "instantiation": "true", "inherits": "does not exist", "layer_height": "0.12" })");
        load(profiles / "Vendor" / "process" / "orphan.json");
        REQUIRE(missing_parent == "does not exist");
        REQUIRE(config.opt_float("layer_height") == Catch::Approx(0.12));
    }

    SECTION("presets that inherit from each other do not hang") {
        load(profiles / "Vendor" / "process" / "loop.json");
        REQUIRE(missing_parent == "loop");
        REQUIRE(config.opt_float("layer_height") == Catch::Approx(0.1));
    }
}
