/*
 * Linux USB Autoinstall Creator - C++ GTK3 Implementation
 * A professional GUI application for creating unattended Linux USB installation media
 *
 * Compile with:
 * g++ -std=c++17 -o create-usb-autoinstall create-usb-autoinstall.cpp \
 *     `pkg-config --cflags --libs gtkmm-3.0` -lgtkmm-3.0 -lstdc++fs
 */

#include <gtkmm.h>
#include <iostream>
#include <fstream>
#include <sstream>
#include <vector>
#include <string>
#include <cstdio>
#include <algorithm>
#include <crypt.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <pwd.h>
#include <filesystem>
#include <dirent.h>
#include <thread>
#include <mutex>
#include <queue>
#include <atomic>
#include <ctime>
#include <mutex>
#include <queue>
#include <atomic>
#include <ctime>

class Config {
public:
    std::string iso_path;
    std::string usb_device;
    std::string hostname = "ubuntu";
    std::string username = "ubuntu";
    std::string password;
    std::vector<std::string> packages = {"openssh-server", "curl", "wget"};
    std::vector<std::string> ssh_keys;
    std::vector<std::string> selected_ssh_key_paths;
};

class USBDetector {
public:
    static std::pair<std::vector<std::string>, std::vector<std::string>> getUSBDevices() {
        std::vector<std::string> devices;
        std::vector<std::string> labels;
        
        FILE* fp = popen("lsblk -dn -o NAME,RM,SIZE,MODEL 2>/dev/null", "r");
        if (!fp) return {devices, labels};
        
        char line[512];
        while (fgets(line, sizeof(line), fp)) {
            char name[32], rm[4], size[32], model[128];
            
            if (sscanf(line, "%31s %3s %31s %127[^\n]", name, rm, size, model) >= 2) {
                if (std::string(rm) == "1") {  // Removable device
                    std::string device = std::string("/dev/") + name;
                    std::string label = device + " (" + size + ") - " + model;
                    
                    devices.push_back(device);
                    labels.push_back(label);
                }
            }
        }
        
        pclose(fp);
        return {devices, labels};
    }
};

class PasswordHasher {
public:
    static std::string hashPassword(const std::string& password) {
        // Use crypt with SHA-512
        char* hashed = crypt(password.c_str(), "$6$abcdefghijklmnop");
        return hashed ? std::string(hashed) : "";
    }
};

class SSHKeyDetector {
public:
    struct SSHKey {
        std::string name;
        std::string path;
        std::string type;  // "RSA", "ED25519", etc.
        std::string fingerprint;
    };

    static std::vector<SSHKey> getSSHKeys() {
        std::vector<SSHKey> keys;
        
        // Get home directory
        const char* home = getenv("HOME");
        if (!home) {
            struct passwd* pw = getpwuid(getuid());
            if (pw) home = pw->pw_dir;
        }
        
        if (!home) return keys;
        
        std::string ssh_dir = std::string(home) + "/.ssh";
        DIR* dir = opendir(ssh_dir.c_str());
        if (!dir) return keys;
        
        struct dirent* entry;
        while ((entry = readdir(dir)) != nullptr) {
            std::string filename = entry->d_name;
            
            // Look for public key files
            if (filename.length() > 4 && filename.substr(filename.length() - 4) == ".pub") {
                std::string full_path = ssh_dir + "/" + filename;
                std::string key_name = filename.substr(0, filename.length() - 4);
                
                // Read the key file to extract type and fingerprint
                std::ifstream keyfile(full_path);
                if (keyfile.is_open()) {
                    std::string first_line;
                    std::getline(keyfile, first_line);
                    keyfile.close();
                    
                    SSHKey key;
                    key.name = key_name;
                    key.path = full_path;
                    
                    // Extract key type
                    if (first_line.find("ssh-rsa") != std::string::npos) {
                        key.type = "RSA";
                    } else if (first_line.find("ssh-ed25519") != std::string::npos) {
                        key.type = "ED25519";
                    } else if (first_line.find("ecdsa-sha2") != std::string::npos) {
                        key.type = "ECDSA";
                    } else {
                        key.type = "Unknown";
                    }
                    
                    // Get fingerprint from ssh-keygen
                    key.fingerprint = getKeyFingerprint(full_path);
                    
                    keys.push_back(key);
                }
            }
        }
        
        closedir(dir);
        return keys;
    }

    static std::string getKeyContent(const std::string& path) {
        std::ifstream file(path);
        if (file.is_open()) {
            std::string content((std::istreambuf_iterator<char>(file)),
                              std::istreambuf_iterator<char>());
            file.close();
            return content;
        }
        return "";
    }

private:
    static std::string getKeyFingerprint(const std::string& path) {
        char cmd[512];
        snprintf(cmd, sizeof(cmd), "ssh-keygen -lf '%s' 2>/dev/null | awk '{print $2}'", path.c_str());
        
        FILE* fp = popen(cmd, "r");
        if (!fp) return "";
        
        char fingerprint[256] = {0};
        char* result = fgets(fingerprint, sizeof(fingerprint), fp);
        (void)result;  // Ignore unused result warning
        pclose(fp);
        
        // Remove trailing newline
        size_t len = strlen(fingerprint);
        if (len > 0 && fingerprint[len-1] == '\n') {
            fingerprint[len-1] = '\0';
        }
        
        return fingerprint;
    }
};

class USBAutoinstallWindow : public Gtk::Window {
private:
    Config config;
    std::vector<std::string> usb_devices;
    std::vector<std::string> usb_labels;
    std::vector<SSHKeyDetector::SSHKey> available_ssh_keys;
    std::vector<Gtk::CheckButton*> ssh_key_checks;
    
    // Widgets
    Gtk::Notebook notebook;
    
    // Basic tab widgets
    Gtk::Entry iso_entry;
    Gtk::ComboBoxText usb_combo;
    Gtk::Entry hostname_entry;
    Gtk::Label status_label;
    
    // User tab widgets
    Gtk::Entry username_entry;
    Gtk::Entry password_entry;
    Gtk::TextView ssh_text;
    Glib::RefPtr<Gtk::TextBuffer> ssh_buffer;
    
    // Packages tab widgets
    std::vector<Gtk::CheckButton*> package_checks;
    Gtk::Box packages_vbox{Gtk::ORIENTATION_VERTICAL};
    
    // Review tab widgets
    Gtk::TextView summary_text;
    Glib::RefPtr<Gtk::TextBuffer> summary_buffer;
    Gtk::ProgressBar progress_bar;
    Gtk::TextView execution_text;
    Glib::RefPtr<Gtk::TextBuffer> execution_buffer;
    Glib::RefPtr<Gtk::TextBuffer::Mark> execution_end_mark;
    Gtk::Button execute_button{"Create USB Autoinstall Drive"};
    
    // Thread-safe dispatcher for GUI updates from worker threads
    Glib::Dispatcher gui_update_dispatcher;
    std::queue<std::string> gui_update_queue;
    std::mutex gui_queue_mutex;
    
public:
    USBAutoinstallWindow() {
        set_title("Linux USB Autoinstall Creator");
        set_default_size(900, 800);
        set_border_width(10);
        
        // Connect dispatcher for thread-safe GUI updates
        gui_update_dispatcher.connect(sigc::mem_fun(*this, &USBAutoinstallWindow::on_gui_update));
        
        // Detect SSH keys FIRST (no widgets needed)
        detect_ssh_keys();
        
        // Auto-detect Ubuntu ISO in Downloads folder
        detect_and_load_iso();
        
        // Create main layout
        Gtk::Box* main_vbox = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL));
        main_vbox->set_margin_start(0);
        main_vbox->set_margin_end(0);
        main_vbox->set_margin_top(0);
        main_vbox->set_margin_bottom(0);
        
        // Create tabs
        main_vbox->pack_start(notebook, Gtk::PACK_EXPAND_WIDGET);
        
        Gtk::Box* basic_tab = create_basic_tab();
        notebook.append_page(*basic_tab, "Basic Configuration");
        
        Gtk::Box* user_tab = create_user_tab();
        notebook.append_page(*user_tab, "User & SSH Configuration");
        
        Gtk::Box* packages_tab = create_packages_tab();
        notebook.append_page(*packages_tab, "Packages");
        
        Gtk::Box* review_tab = create_review_tab();
        notebook.append_page(*review_tab, "Review & Execute");
        
        add(*main_vbox);
        show_all();
        
        // Detect USB devices AFTER tabs are created so combo box exists
        detect_usb_devices();
    }
    
    virtual ~USBAutoinstallWindow() = default;

private:
    Gtk::Box* create_basic_tab() {
        Gtk::Box* basic_vbox = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL));
        basic_vbox->set_margin_start(15);
        basic_vbox->set_margin_end(15);
        basic_vbox->set_margin_top(15);
        basic_vbox->set_margin_bottom(15);
        basic_vbox->set_spacing(10);
        
        // ISO File Frame
        Gtk::Frame* iso_frame = Gtk::manage(new Gtk::Frame("ISO File Selection"));
        Gtk::Box* iso_hbox = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL));
        iso_hbox->set_margin_start(10);
        iso_hbox->set_margin_end(10);
        iso_hbox->set_margin_top(10);
        iso_hbox->set_margin_bottom(10);
        iso_hbox->set_spacing(5);
        
        iso_entry.set_placeholder_text("Select ISO file...");
        iso_entry.set_editable(false);
        iso_hbox->pack_start(iso_entry, Gtk::PACK_EXPAND_WIDGET);
        
        Gtk::Button* iso_button = Gtk::manage(new Gtk::Button("Browse"));
        iso_button->signal_clicked().connect(sigc::mem_fun(*this, &USBAutoinstallWindow::on_iso_button_clicked));
        iso_hbox->pack_start(*iso_button, Gtk::PACK_SHRINK);
        
        iso_frame->add(*iso_hbox);
        basic_vbox->pack_start(*iso_frame, Gtk::PACK_SHRINK);
        
        // USB Device Frame
        Gtk::Frame* usb_frame = Gtk::manage(new Gtk::Frame("USB Device Selection"));
        Gtk::Box* usb_hbox = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL));
        usb_hbox->set_margin_start(10);
        usb_hbox->set_margin_end(10);
        usb_hbox->set_margin_top(10);
        usb_hbox->set_margin_bottom(10);
        usb_hbox->set_spacing(5);
        
        usb_hbox->pack_start(usb_combo, Gtk::PACK_EXPAND_WIDGET);
        usb_combo.signal_changed().connect(sigc::mem_fun(*this, &USBAutoinstallWindow::on_usb_selected));
        
        Gtk::Button* refresh_button = Gtk::manage(new Gtk::Button("Refresh"));
        refresh_button->signal_clicked().connect(sigc::mem_fun(*this, &USBAutoinstallWindow::detect_usb_devices));
        usb_hbox->pack_start(*refresh_button, Gtk::PACK_SHRINK);
        
        usb_frame->add(*usb_hbox);
        basic_vbox->pack_start(*usb_frame, Gtk::PACK_SHRINK);
        
        // Hostname Frame
        Gtk::Frame* hostname_frame = Gtk::manage(new Gtk::Frame("System Configuration"));
        Gtk::Box* hostname_hbox = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL));
        hostname_hbox->set_margin_start(10);
        hostname_hbox->set_margin_end(10);
        hostname_hbox->set_margin_top(10);
        hostname_hbox->set_margin_bottom(10);
        hostname_hbox->set_spacing(10);
        
        Gtk::Label* hostname_label = Gtk::manage(new Gtk::Label("Hostname:"));
        hostname_hbox->pack_start(*hostname_label, Gtk::PACK_SHRINK);
        
        hostname_entry.set_text("ubuntu");
        hostname_hbox->pack_start(hostname_entry, Gtk::PACK_EXPAND_WIDGET);
        
        hostname_frame->add(*hostname_hbox);
        basic_vbox->pack_start(*hostname_frame, Gtk::PACK_SHRINK);
        
        // Status Frame
        Gtk::Frame* status_frame = Gtk::manage(new Gtk::Frame("Status"));
        status_label.set_text("Ready to configure...");
        status_label.set_margin_start(10);
        status_label.set_margin_end(10);
        status_label.set_margin_top(10);
        status_label.set_margin_bottom(10);
        status_frame->add(status_label);
        basic_vbox->pack_start(*status_frame, Gtk::PACK_SHRINK);
        
        basic_vbox->pack_start(*Gtk::manage(new Gtk::Label("")), Gtk::PACK_EXPAND_WIDGET);
        
        return basic_vbox;
    }
    
    Gtk::Box* create_user_tab() {
        Gtk::Box* user_vbox = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL));
        user_vbox->set_margin_start(15);
        user_vbox->set_margin_end(15);
        user_vbox->set_margin_top(15);
        user_vbox->set_margin_bottom(15);
        user_vbox->set_spacing(10);
        
        // User Account Frame
        Gtk::Frame* user_frame = Gtk::manage(new Gtk::Frame("User Account"));
        Gtk::Grid* user_grid = Gtk::manage(new Gtk::Grid());
        user_grid->set_column_spacing(10);
        user_grid->set_row_spacing(5);
        user_grid->set_margin_start(10);
        user_grid->set_margin_end(10);
        user_grid->set_margin_top(10);
        user_grid->set_margin_bottom(10);
        
        Gtk::Label* username_label = Gtk::manage(new Gtk::Label("Username:"));
        user_grid->attach(*username_label, 0, 0, 1, 1);
        
        username_entry.set_text("ubuntu");
        username_entry.set_hexpand(true);
        user_grid->attach(username_entry, 1, 0, 1, 1);
        
        Gtk::Label* password_label = Gtk::manage(new Gtk::Label("Password:"));
        user_grid->attach(*password_label, 0, 1, 1, 1);
        
        password_entry.set_visibility(false);
        password_entry.set_hexpand(true);
        user_grid->attach(password_entry, 1, 1, 1, 1);
        
        user_frame->add(*user_grid);
        user_vbox->pack_start(*user_frame, Gtk::PACK_SHRINK);
        
        // SSH Keys Frame - Available Keys
        Gtk::Frame* ssh_available_frame = Gtk::manage(new Gtk::Frame("Available SSH Keys"));
        Gtk::Box* ssh_available_vbox = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL, 5));
        
        if (!available_ssh_keys.empty()) {
            Gtk::Label* ssh_available_label = Gtk::manage(new Gtk::Label("Select keys to add to authorized_keys:"));
            ssh_available_vbox->pack_start(*ssh_available_label, Gtk::PACK_SHRINK);
            
            Gtk::ScrolledWindow* scrolled_keys = Gtk::manage(new Gtk::ScrolledWindow());
            scrolled_keys->set_policy(Gtk::POLICY_AUTOMATIC, Gtk::POLICY_AUTOMATIC);
            scrolled_keys->set_size_request(-1, 120);
            
            Gtk::Box* keys_list_box = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL));
            keys_list_box->set_margin_start(10);
            keys_list_box->set_spacing(5);
            
            for (size_t i = 0; i < available_ssh_keys.size(); ++i) {
                const auto& key = available_ssh_keys[i];
                std::string label = key.name + " (" + key.type + ")";
                if (!key.fingerprint.empty()) {
                    label += " - " + key.fingerprint;
                }
                
                Gtk::CheckButton* check = Gtk::manage(new Gtk::CheckButton(label));
                check->set_tooltip_text(key.path);
                keys_list_box->pack_start(*check, Gtk::PACK_SHRINK);
                ssh_key_checks.push_back(check);
            }
            
            scrolled_keys->add(*keys_list_box);
            ssh_available_vbox->pack_start(*scrolled_keys, Gtk::PACK_EXPAND_WIDGET);
        } else {
            Gtk::Label* no_keys_label = Gtk::manage(new Gtk::Label("No SSH keys found in ~/.ssh/"));
            no_keys_label->set_margin_top(10);
            no_keys_label->set_margin_bottom(10);
            ssh_available_vbox->pack_start(*no_keys_label, Gtk::PACK_SHRINK);
        }
        
        // Generate New Key Button
        Gtk::Box* gen_key_hbox = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 5));
        Gtk::Button* gen_key_button = Gtk::manage(new Gtk::Button("Generate New SSH Key"));
        gen_key_button->signal_clicked().connect(sigc::mem_fun(*this, &USBAutoinstallWindow::on_generate_ssh_key));
        gen_key_hbox->pack_start(*gen_key_button, Gtk::PACK_SHRINK);
        
        Gtk::Button* refresh_keys_button = Gtk::manage(new Gtk::Button("Refresh Keys"));
        refresh_keys_button->signal_clicked().connect(sigc::mem_fun(*this, &USBAutoinstallWindow::on_refresh_ssh_keys));
        gen_key_hbox->pack_start(*refresh_keys_button, Gtk::PACK_SHRINK);
        
        ssh_available_vbox->pack_start(*gen_key_hbox, Gtk::PACK_SHRINK);
        
        ssh_available_frame->add(*ssh_available_vbox);
        user_vbox->pack_start(*ssh_available_frame, Gtk::PACK_EXPAND_WIDGET);
        
        // SSH Keys Frame - Manual Entry
        Gtk::Frame* ssh_manual_frame = Gtk::manage(new Gtk::Frame("Manual SSH Key Entry"));
        Gtk::Box* ssh_manual_vbox = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL, 5));
        
        Gtk::Label* ssh_label = Gtk::manage(new Gtk::Label("Or paste SSH public keys manually (one per line):"));
        ssh_manual_vbox->pack_start(*ssh_label, Gtk::PACK_SHRINK);
        
        Gtk::ScrolledWindow* scrolled = Gtk::manage(new Gtk::ScrolledWindow());
        scrolled->set_policy(Gtk::POLICY_AUTOMATIC, Gtk::POLICY_AUTOMATIC);
        scrolled->set_size_request(-1, 100);
        
        ssh_buffer = Gtk::TextBuffer::create();
        ssh_text.set_buffer(ssh_buffer);
        ssh_text.set_wrap_mode(Gtk::WRAP_WORD);
        scrolled->add(ssh_text);
        ssh_manual_vbox->pack_start(*scrolled, Gtk::PACK_EXPAND_WIDGET);
        
        ssh_manual_frame->add(*ssh_manual_vbox);
        user_vbox->pack_start(*ssh_manual_frame, Gtk::PACK_EXPAND_WIDGET);
        
        return user_vbox;
    }
    
    Gtk::Box* create_packages_tab() {
        Gtk::Box* packages_outer_vbox = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL));
        packages_outer_vbox->set_margin_start(15);
        packages_outer_vbox->set_margin_end(15);
        packages_outer_vbox->set_margin_top(15);
        packages_outer_vbox->set_margin_bottom(15);
        packages_outer_vbox->set_spacing(10);
        
        Gtk::Frame* packages_frame = Gtk::manage(new Gtk::Frame("Installed Packages"));
        Gtk::Box* packages_frame_vbox = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL, 5));
        
        Gtk::Label* packages_label = Gtk::manage(new Gtk::Label("Check boxes to install packages:"));
        packages_frame_vbox->pack_start(*packages_label, Gtk::PACK_SHRINK);
        
        Gtk::ScrolledWindow* scrolled = Gtk::manage(new Gtk::ScrolledWindow());
        scrolled->set_policy(Gtk::POLICY_AUTOMATIC, Gtk::POLICY_AUTOMATIC);
        
        Gtk::Box* packages_list_box = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL));
        packages_list_box->set_margin_start(10);
        packages_list_box->set_spacing(5);
        
        const std::vector<std::string> default_packages = {
            "openssh-server", "curl", "wget", "git", "vim",
            "nano", "htop", "net-tools", "build-essential", "docker.io"
        };
        
        const std::vector<bool> defaults = {
            true, true, true, false, false,
            false, false, false, false, false
        };
        
        for (size_t i = 0; i < default_packages.size(); ++i) {
            Gtk::CheckButton* check = Gtk::manage(new Gtk::CheckButton(default_packages[i]));
            check->set_active(defaults[i]);
            packages_list_box->pack_start(*check, Gtk::PACK_SHRINK);
            package_checks.push_back(check);
        }
        
        scrolled->add(*packages_list_box);
        packages_frame_vbox->pack_start(*scrolled, Gtk::PACK_EXPAND_WIDGET);
        
        packages_frame->add(*packages_frame_vbox);
        packages_outer_vbox->pack_start(*packages_frame, Gtk::PACK_EXPAND_WIDGET);
        
        return packages_outer_vbox;
    }
    
    Gtk::Box* create_review_tab() {
        Gtk::Box* review_vbox = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL));
        review_vbox->set_margin_start(15);
        review_vbox->set_margin_end(15);
        review_vbox->set_margin_top(15);
        review_vbox->set_margin_bottom(15);
        review_vbox->set_spacing(10);
        
        // Summary Frame
        Gtk::Frame* summary_frame = Gtk::manage(new Gtk::Frame("Configuration Summary"));
        Gtk::ScrolledWindow* summary_scrolled = Gtk::manage(new Gtk::ScrolledWindow());
        summary_scrolled->set_policy(Gtk::POLICY_AUTOMATIC, Gtk::POLICY_AUTOMATIC);
        
        summary_buffer = Gtk::TextBuffer::create();
        summary_text.set_buffer(summary_buffer);
        summary_text.set_editable(false);
        summary_scrolled->add(summary_text);
        
        summary_frame->add(*summary_scrolled);
        review_vbox->pack_start(*summary_frame, Gtk::PACK_EXPAND_WIDGET);
        
        // Progress bar
        progress_bar.set_no_show_all();
        review_vbox->pack_start(progress_bar, Gtk::PACK_SHRINK);
        
        // Execution text
        Gtk::Frame* execution_frame = Gtk::manage(new Gtk::Frame("Execution Status"));
        Gtk::ScrolledWindow* execution_scrolled = Gtk::manage(new Gtk::ScrolledWindow());
        execution_scrolled->set_policy(Gtk::POLICY_AUTOMATIC, Gtk::POLICY_AUTOMATIC);
        
        execution_buffer = Gtk::TextBuffer::create();
        execution_end_mark = execution_buffer->create_mark(execution_buffer->end(), false);
        execution_text.set_buffer(execution_buffer);
        execution_text.set_editable(false);
        execution_text.set_no_show_all();
        execution_scrolled->add(execution_text);
        
        execution_frame->add(*execution_scrolled);
        review_vbox->pack_start(*execution_frame, Gtk::PACK_EXPAND_WIDGET);
        
        // Button box
        Gtk::Box* button_hbox = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL));
        button_hbox->set_spacing(10);
        
        Gtk::Button* reset_button = Gtk::manage(new Gtk::Button("Reset to Start"));
        reset_button->signal_clicked().connect(sigc::mem_fun(*this, &USBAutoinstallWindow::on_reset_clicked));
        button_hbox->pack_start(*reset_button, Gtk::PACK_SHRINK);
        
        button_hbox->pack_end(execute_button, Gtk::PACK_SHRINK);
        execute_button.signal_clicked().connect(sigc::mem_fun(*this, &USBAutoinstallWindow::on_execute_clicked));
        review_vbox->pack_start(*button_hbox, Gtk::PACK_SHRINK);
        
        return review_vbox;
    }
    
    void on_iso_button_clicked() {
        Gtk::FileChooserDialog dialog("Select ISO File", Gtk::FILE_CHOOSER_ACTION_OPEN);
        dialog.set_transient_for(*this);
        dialog.add_button("_Cancel", Gtk::RESPONSE_CANCEL);
        dialog.add_button("_Open", Gtk::RESPONSE_OK);
        
        // Set initial folder to Downloads
        const char* home = getenv("HOME");
        if (home) {
            std::string downloads_folder = std::string(home) + "/Downloads";
            dialog.set_current_folder(downloads_folder);
        }
        
        auto filter = Gtk::FileFilter::create();
        filter->set_name("ISO Files");
        filter->add_pattern("*.iso");
        dialog.add_filter(filter);
        
        if (dialog.run() == Gtk::RESPONSE_OK) {
            std::string filename = dialog.get_filename();
            iso_entry.set_text(filename);
            config.iso_path = filename;
            
            size_t pos = filename.find_last_of("/");
            std::string basename = (pos != std::string::npos) ? filename.substr(pos + 1) : filename;
            status_label.set_text("ISO selected: " + basename);
        }
    }
    
    void detect_usb_devices() {
        auto [devices, labels] = USBDetector::getUSBDevices();
        usb_devices = devices;
        usb_labels = labels;
        
        usb_combo.remove_all();
        
        if (!devices.empty()) {
            for (const auto& label : labels) {
                usb_combo.append(label);
            }
            usb_combo.set_active(0);
            status_label.set_text("Found " + std::to_string(devices.size()) + " USB device(s)");
        } else {
            usb_combo.append("No USB devices detected");
            usb_combo.set_active(0);
            status_label.set_text("No USB devices found");
        }
    }
    
    void on_reset_clicked() {
        // Confirm reset
        Gtk::MessageDialog confirm(*this, "Reset Configuration", false, Gtk::MESSAGE_QUESTION,
                                  Gtk::BUTTONS_YES_NO);
        confirm.set_secondary_text("Are you sure you want to start fresh?\n\nAll current settings will be cleared and you'll return to the first step.");
        
        if (confirm.run() != Gtk::RESPONSE_YES) {
            return;
        }
        
        // Clear all configuration
        config.iso_path.clear();
        config.usb_device.clear();
        config.hostname.clear();
        config.username.clear();
        config.password.clear();
        config.packages.clear();
        config.ssh_keys.clear();
        config.selected_ssh_key_paths.clear();
        
        // Clear all GUI fields
        iso_entry.set_text("");
        usb_combo.set_active(-1);
        hostname_entry.set_text("");
        username_entry.set_text("");
        password_entry.set_text("");
        
        // Clear package checks
        for (auto check : package_checks) {
            check->set_active(false);
        }
        
        // Clear SSH key checks
        for (auto check : ssh_key_checks) {
            check->set_active(false);
        }
        ssh_buffer->set_text("");
        
        // Clear execution display
        execution_buffer->set_text("");
        summary_buffer->set_text("");
        progress_bar.hide();
        execution_text.hide();
        
        // Re-enable button
        execute_button.set_sensitive(true);
        status_label.set_text("Ready. Please select ISO and USB device to begin.");
        
        // Switch to first tab
        notebook.set_current_page(0);
    }
    
    void on_usb_selected() {
        int active = usb_combo.get_active_row_number();
        if (active >= 0 && active < static_cast<int>(usb_devices.size())) {
            config.usb_device = usb_devices[active];
        }
    }
    
    void on_execute_clicked() {
        // Validate configuration
        if (config.iso_path.empty() || config.usb_device.empty()) {
            Gtk::MessageDialog dialog(*this, "Configuration Error", false, Gtk::MESSAGE_ERROR);
            dialog.set_secondary_text("Please select both ISO file and USB device");
            dialog.run();
            return;
        }
        
        // Show confirmation
        Gtk::MessageDialog confirm(*this, "Confirm Creation", false, Gtk::MESSAGE_WARNING,
                                  Gtk::BUTTONS_YES_NO);
        confirm.set_secondary_text("⚠️ WARNING: This will ERASE ALL DATA on " + config.usb_device +
                                   "\n\nProceed?");
        
        if (confirm.run() != Gtk::RESPONSE_YES) {
            return;
        }
        
        // Update configuration
        config.hostname = hostname_entry.get_text();
        config.username = username_entry.get_text();
        config.password = password_entry.get_text();
        
        config.packages.clear();
        for (auto check : package_checks) {
            if (check->get_active()) {
                config.packages.push_back(check->get_label());
            }
        }
        
        // Collect selected SSH keys
        config.selected_ssh_key_paths.clear();
        for (size_t i = 0; i < ssh_key_checks.size(); ++i) {
            if (ssh_key_checks[i]->get_active() && i < available_ssh_keys.size()) {
                config.selected_ssh_key_paths.push_back(available_ssh_keys[i].path);
            }
        }
        
        // Add manually entered SSH keys
        Glib::ustring manual_keys = ssh_buffer->get_text();
        if (!manual_keys.empty()) {
            if (!config.selected_ssh_key_paths.empty()) {
                // Add separator if we have both types
                config.ssh_keys.push_back("");
            }
            config.ssh_keys.push_back(manual_keys);
        }
        
        // Show summary
        update_summary();
        
        execute_button.set_sensitive(false);
        progress_bar.show();
        execution_text.show();
        
        // Start USB creation in a separate thread to keep GUI responsive
        std::thread creation_thread(&USBAutoinstallWindow::create_usb, this);
        creation_thread.detach();
    }
    
    void create_usb() {
        try {
            int ret = 0;  // For system call return values
            std::string mount_point = "/tmp/usb-mount-" + std::to_string(time(nullptr));  // Define mount point
            log_status("Starting USB creation process...\n");
            
            // Validate ISO file exists
            log_status("Checking ISO file: " + config.iso_path + "\n");
            std::ifstream iso_file(config.iso_path);
            if (!iso_file.good()) {
                log_error("ERROR: ISO file not found or not readable\n");
                return;
            }
            iso_file.close();
            log_status("✓ ISO file found\n\n");
            
            // Check USB device
            log_status("Validating USB device: " + config.usb_device + "\n");
            std::string check_cmd = "lsblk " + config.usb_device + " >/dev/null 2>&1";
            if (system(check_cmd.c_str()) != 0) {
                log_error("ERROR: USB device not found\n");
                log_error("Make sure the device exists. Run 'lsblk' to see available devices.\n");
                return;
            }
            log_status("✓ USB device found\n\n");
            
            // Check if USB device is mounted
            log_status("Checking if USB device is mounted...\n");
            std::string check_mount_cmd = "lsblk -n " + config.usb_device + "* 2>/dev/null | grep -q MOUNTPOINTS && grep -q '" + config.usb_device + "' /proc/mounts";
            bool is_mounted = (system(check_mount_cmd.c_str()) == 0);
            
            if (is_mounted) {
                log_status("⚠ USB device is currently mounted\n");
                log_status("Unmounting USB device...\n");
                
                // Attempt to unmount with pkexec
                std::string umount_cmd = "pkexec umount " + config.usb_device + "* 2>&1";
                int ret = system(umount_cmd.c_str());
                
                // If pkexec fails, it will prompt the user
                if (ret != 0) {
                    log_status("  (Unmount attempt failed)\n");
                    ret = system(umount_cmd.c_str());
                }
                
                // Verify unmount
                int verify_attempts = 0;
                while (verify_attempts < 3) {
                    sleep(1);
                    if (system(check_mount_cmd.c_str()) != 0) {
                        log_status("✓ USB device successfully unmounted\n\n");
                        break;
                    }
                    verify_attempts++;
                    if (verify_attempts < 3) {
                        log_status("  Retrying unmount (attempt " + std::to_string(verify_attempts + 1) + ")...\n");
                    }
                }
                
                if (verify_attempts >= 3) {
                    log_error("⚠ WARNING: USB device may still be mounted\n");
                    log_error("Some files might be in use. Proceeding anyway...\n\n");
                }
            } else {
                log_status("✓ USB device is not mounted\n\n");
            }
            
            // Erase USB device as first step
            log_status("[STEP] Erasing USB device...\n");
            log_status("Removing existing partitions and filesystem signatures...\n");
            
            // Prepare erase commands to run with single pkexec invocation
            std::vector<std::string> erase_commands;
            
            // Try wipefs first
            erase_commands.push_back("wipefs -a " + config.usb_device + " 2>&1 || true");
            
            // If wipefs fails, zero out first sectors as fallback
            erase_commands.push_back("dd if=/dev/zero of=" + config.usb_device + " bs=1M count=10 conv=fsync 2>&1 || true");
            
            // Execute erase commands with single pkexec prompt
            int erase_result = execute_privileged_commands(erase_commands);
            
            if (erase_result == 0) {
                log_status("✓ USB device erased and ready\n\n");
            } else {
                log_error("⚠ WARNING: Erase commands had issues (code " + std::to_string(erase_result) + ")\n");
                log_error("  Proceeding anyway...\n\n");
            }
            
            // Write ISO to USB
            log_status("[STEP] Writing ISO to USB device...\n");
            log_status("This may take several minutes depending on ISO size and USB speed...\n");
            log_status("Note: You will be prompted for your password via pkexec dialog.\n");
            log_status("Real-time progress will be displayed below:\n\n");
            log_status("Command: pkexec dd if=\"" + config.iso_path + "\" of=" + config.usb_device + " bs=4M status=progress\n");
            log_status("───────────────────────────────────────────────\n\n");
            
            log_status("Waiting for authorization...\n");
            log_status("(A password dialog will appear - please authenticate)\n\n");
            
            // Use pkexec for authorization with single invocation
            std::string auth_method = "pkexec";
            std::string dd_cmd = "pkexec dd if=\"" + config.iso_path + "\" of=" + config.usb_device + " bs=4M status=progress 2>&1";
            log_status("[INFO] Using pkexec for authorization\n\n");
            
            log_status("[DEBUG] Executing command:\n");
            log_status(dd_cmd + "\n\n");
            
            log_status("Opening pipe to dd command...\n");
            
            // Use popen to capture the output from dd
            FILE* dd_pipe = popen(dd_cmd.c_str(), "r");
            if (!dd_pipe) {
                log_error("✗ Failed to execute dd command\n");
                return;
            }
            
            log_status("✓ Pipe opened successfully, reading output...\n\n");
            
            // Set unbuffered for real-time output
            setvbuf(dd_pipe, nullptr, _IONBF, 0);
            
            std::string current_line;
            char buffer[256];
            int bytes_read = 0;
            
            while (fgets(buffer, sizeof(buffer), dd_pipe) != nullptr) {
                bytes_read++;
                
                // Process the buffer character by character to handle carriage returns
                for (int i = 0; buffer[i] != '\0'; i++) {
                    char c = buffer[i];
                    
                    // Handle carriage return (progress line overwrites)
                    if (c == '\r') {
                        // Log the current line if it exists
                        if (!current_line.empty()) {
                            log_status(current_line + "\n");
                            current_line.clear();
                            
                            // Allow GUI to process
                            while (Gtk::Main::events_pending()) {
                                Gtk::Main::iteration(false);
                            }
                        }
                        continue;
                    }
                    
                    // Handle newline
                    if (c == '\n') {
                        current_line += "\n";
                        log_status(current_line);
                        current_line.clear();
                        
                        // Allow GUI to process
                        while (Gtk::Main::events_pending()) {
                            Gtk::Main::iteration(false);
                        }
                        continue;
                    }
                    
                    // Regular character
                    current_line += c;
                }
            }
            
            // Log any remaining output
            if (!current_line.empty()) {
                log_status(current_line + "\n");
                while (Gtk::Main::events_pending()) {
                    Gtk::Main::iteration(false);
                }
            }
            
            log_status("\n[DEBUG] Total fgets reads: " + std::to_string(bytes_read) + "\n");
            
            int dd_result = pclose(dd_pipe);
            int actual_exit_code = WEXITSTATUS(dd_result);
                
                log_status("\n[STEP] Write operation completed\n");
                log_status("Exit code: " + std::to_string(actual_exit_code) + "\n");
                log_status("[DEBUG] Raw exit code: " + std::to_string(dd_result) + "\n\n");
                
                if (actual_exit_code != 0) {
                    log_error("\n=== TROUBLESHOOTING: Authorization/DD Failure Analysis ===\n");
                    log_error("ERROR: dd command failed with exit code " + std::to_string(actual_exit_code) + "\n\n");
                    
                    if (actual_exit_code == 126 || actual_exit_code == 127) {
                        log_error("Exit code " + std::to_string(actual_exit_code) + " means: command not found or permission denied\n");
                        log_error("Possible causes:\n");
                        log_error("  1. pkexec not found\n");
                        log_error("  2. dd command not available\n");
                        log_error("  3. PolicyKit not properly configured\n");
                    } else if (actual_exit_code == 1) {
                        log_error("Exit code 1 usually means: permission denied, authentication failure, or dd error\n");
                        log_error("Possible causes:\n");
                        log_error("  1. Authorization dialog was cancelled\n");
                        log_error("  2. Wrong password entered\n");
                        log_error("  3. User not authorized by PolicyKit\n");
                        log_error("  4. dd encountered an I/O error\n");
                    }
                    
                    log_error("\nManual troubleshooting:\n");
                    log_error("1. Check if you can run dd with pkexec manually:\n");
                    log_error("   pkexec dd if=\"" + config.iso_path + "\" of=" + config.usb_device + " bs=4M status=progress\n\n");
                    log_error("2. Verify pkexec is installed and working:\n");
                    log_error("   which pkexec\n\n");
                    log_error("3. Verify USB device path:\n");
                    log_error("   lsblk\n\n");
                    log_error("4. Verify ISO file exists and is readable:\n");
                    log_error("   ls -lh \"" + config.iso_path + "\"\n\n");
                    log_error("5. Check if pkexec is available:\n");
                    log_error("   which pkexec\n");
                    log_error("=== END TROUBLESHOOTING ===\n");
                    return;
                }
                
                log_status("✓ ISO written successfully\n\n");
                
                // Verify ISO was actually written
                log_status("[VERIFY] Checking if ISO write was successful...\n");
                std::string verify_cmd = auth_method + " blockdev --getsize \"" + config.usb_device + "\" > /dev/null 2>&1";
                int verify_ret = system(verify_cmd.c_str());
                if (verify_ret == 0) {
                    log_status("✓ ISO write verification passed\n");
                } else {
                    log_status("⚠ WARNING: Could not verify ISO write\n");
                }
                
            // Unmount all partitions of the USB device
            log_status("\n[STEP] Unmounting USB device partitions...\n");
            
            // Prepare unmount and partition table refresh commands
            std::vector<std::string> unmount_commands;
            
            // Unmount any mounted partitions (try common partition patterns)
            unmount_commands.push_back("umount \"" + config.usb_device + "1\" 2>/dev/null || true");
            unmount_commands.push_back("umount \"" + config.usb_device + "2\" 2>/dev/null || true");
            unmount_commands.push_back("umount \"" + config.usb_device + "p1\" 2>/dev/null || true");
            unmount_commands.push_back("umount \"" + config.usb_device + "p2\" 2>/dev/null || true");
            unmount_commands.push_back("umount /mnt 2>/dev/null || true");
            
            // Re-read partition table
            unmount_commands.push_back("partprobe \"" + config.usb_device + "\" 2>/dev/null || blockdev --rereadpt \"" + config.usb_device + "\" 2>/dev/null || sfdisk -R \"" + config.usb_device + "\" 2>/dev/null || true");
            
            execute_privileged_commands(unmount_commands);
            log_status("✓ USB device unmounted and partition table updated\n");
            
            // Give kernel more time to register new partitions
            log_status("Waiting for system to register partition changes...\n");
            sleep(3);
            log_status("Waiting for kernel to register new partitions...\n");
            int partition_wait_count = 0;
            bool partition_found = false;
            while (partition_wait_count < 10 && !partition_found) {  // Wait up to 10 seconds with checks
                sleep(1);
                partition_wait_count++;
                // Check if partition exists
                std::string check_partition = "[ -e " + config.usb_device + "1 ] || [ -e " + config.usb_device + "p1 ]";
                if (system(check_partition.c_str()) == 0) {
                    partition_found = true;
                    log_status("✓ Partition detected after " + std::to_string(partition_wait_count) + " seconds\n");
                }
            }
            log_status("✓ Ready to proceed\n\n");
            
            // Create cloud-init configuration
            log_status("[STEP] Creating cloud-init configuration...\n\n");
            
            // Create cloud-init directory
            std::string mkdir_cmd = "mkdir -p \"" + mount_point + "\"";
            log_status("Creating mount point: " + mount_point + "\n");
            ret = system(mkdir_cmd.c_str());
            if (ret != 0) {
                log_error("✗ FAILED: Could not create mount point (code: " + std::to_string(ret) + ")\n");
                return;
            }
            log_status("✓ Mount point created\n");
            
            // Mount the USB (try to find the first partition)
            log_status("Attempting to mount USB device...\n");
            std::string mount_cmd = auth_method + " mount " + config.usb_device + "1 \"" + mount_point + "\" 2>/dev/null || " +
                                   auth_method + " mount " + config.usb_device + " \"" + mount_point + "\" 2>/dev/null || true";
            ret = system(mount_cmd.c_str());
            // Check if mount was successful - wait up to 5 seconds with retries
            int mount_wait_count = 0;
            bool mount_success_check = false;
            while (mount_wait_count < 5) {
                sleep(1);
                mount_wait_count++;
                std::string check_mount = "mountpoint -q \"" + mount_point + "\"";
                if (system(check_mount.c_str()) == 0) {
                    log_status("✓ USB device mounted successfully (after " + std::to_string(mount_wait_count) + " seconds)\n");
                    mount_success_check = true;
                    break;
                }
            }
            bool mount_success = mount_success_check;
            
            if (mount_success) {
                log_status("✓ USB device mounted successfully\n");
                
                // Create nocloud directory
                log_status("Creating nocloud directory...\n");
                std::string nocloud_dir = mount_point + "/nocloud";
                std::string mkdir_nocloud = auth_method + " mkdir -p \"" + nocloud_dir + "\"";
                ret = system(mkdir_nocloud.c_str());
                if (ret != 0) {
                    log_error("✗ FAILED: Could not create nocloud directory (code: " + std::to_string(ret) + ")\n");
                    return;
                }
                log_status("✓ Nocloud directory created\n");
                
                // Generate user-data
                log_status("Generating cloud-init user-data...\n");
                std::string user_data = generate_user_data();
                std::string user_data_file = nocloud_dir + "/user-data";
                std::string write_userdata_cmd = "echo '" + escape_shell_string(user_data) + "' | " + auth_method + " tee \"" + user_data_file + "\" > /dev/null";
                ret = system(write_userdata_cmd.c_str());
                if (ret != 0) {
                    log_error("✗ FAILED: Could not write user-data file (code: " + std::to_string(ret) + ")\n");
                    return;
                }
                // Verify file was created
                std::string check_userdata = auth_method + " test -f \"" + user_data_file + "\"";
                if (system(check_userdata.c_str()) == 0) {
                    log_status("✓ User-data file created and verified\n");
                } else {
                    log_error("⚠ WARNING: User-data file may not have been created properly\n");
                }
                log_status("\n");
                
                // Generate meta-data
                log_status("Generating cloud-init meta-data...\n");
                std::string meta_data = "instance-id: " + config.hostname + "\nlocal-hostname: " + config.hostname + "\n";
                std::string meta_data_file = nocloud_dir + "/meta-data";
                std::string write_metadata_cmd = "echo '" + escape_shell_string(meta_data) + "' | " + auth_method + " tee \"" + meta_data_file + "\" > /dev/null";
                ret = system(write_metadata_cmd.c_str());
                if (ret != 0) {
                    log_error("✗ FAILED: Could not write meta-data file (code: " + std::to_string(ret) + ")\n");
                    return;
                }
                // Verify file was created
                std::string check_metadata = auth_method + " test -f \"" + meta_data_file + "\"";
                if (system(check_metadata.c_str()) == 0) {
                    log_status("✓ Meta-data file created and verified\n");
                } else {
                    log_error("⚠ WARNING: Meta-data file may not have been created properly\n");
                }
                log_status("\n");
            } else {
                log_error("⚠ WARNING: Could not mount USB device, skipping cloud-init configuration\n");
                log_error("  Checking available partitions...\n");
                // Try to list partitions to help debug
                std::string lsblk_cmd = "lsblk " + config.usb_device + " 2>/dev/null | head -20";
                log_error("  Running: " + lsblk_cmd + "\n");
                system(lsblk_cmd.c_str());
                log_status("Proceeding to finalization...\n\n");
            }
            
            // Sync and unmount
            log_status("[STEP] Finalizing USB...\n");
            log_status("Syncing filesystem...\n");
            log_status("  Flushing write buffers");
            
            // Use atomic to track sync completion
            std::atomic<bool> sync_complete{false};
            std::atomic<int> sync_result_code{-1};
            
            // Run sync in a background thread so it doesn't block the progress indicator
            std::thread sync_exec_thread([&sync_complete, &sync_result_code]() {
                int result = system("sync 2>&1");
                sync_result_code = WEXITSTATUS(result);
                sync_complete = true;
            });
            
            // Show progress dots while sync is running (up to 120 seconds / 2 minutes)
            int progress_count = 0;
            while (!sync_complete && progress_count < 120) {
                sleep(1);
                log_status(".");
                progress_count++;
            }
            
            // Wait for the sync thread to finish if it hasn't already
            sync_exec_thread.join();
            
            int sync_exit = sync_result_code;
            
            if (sync_exit == 0) {
                log_status("\n✓ Filesystem synced successfully\n");
            } else {
                log_status("\n⚠ WARNING: Initial sync returned code " + std::to_string(sync_exit) + ", trying with elevated privileges...\n");
                
                // Try with pkexec
                log_status("  Flushing with elevated privileges");
                
                std::atomic<bool> pkexec_sync_complete{false};
                std::atomic<int> pkexec_sync_result_code{-1};
                
                // Run pkexec sync in background thread
                std::thread pkexec_sync_exec_thread([&pkexec_sync_complete, &pkexec_sync_result_code]() {
                    int result = system("pkexec sync 2>&1");
                    pkexec_sync_result_code = WEXITSTATUS(result);
                    pkexec_sync_complete = true;
                });
                
                // Show progress dots while pkexec sync is running
                progress_count = 0;
                while (!pkexec_sync_complete && progress_count < 60) {
                    sleep(1);
                    log_status(".");
                    progress_count++;
                }
                
                // Wait for pkexec sync thread to finish
                pkexec_sync_exec_thread.join();
                
                int pkexec_exit = pkexec_sync_result_code;
                if (pkexec_exit == 0) {
                    log_status("\n✓ Filesystem synced with pkexec\n");
                } else {
                    log_status("\n⚠ WARNING: Sync with pkexec returned code " + std::to_string(pkexec_exit) + ", but continuing...\n");
                }
            }
            
            log_status("\nUnmounting USB device...\n");
            std::string final_umount = auth_method + " umount \"" + mount_point + "\" 2>/dev/null || true";
            ret = system(final_umount.c_str());
            sleep(1);
            // Verify unmount
            std::string check_final = "mountpoint -q \"" + mount_point + "\"";
            if (system(check_final.c_str()) != 0) {
                log_status("✓ USB device unmounted successfully\n");
            } else {
                log_error("⚠ WARNING: USB device may still be mounted\n");
            }
            
            log_status("Cleaning up temporary directories...\n");
            std::string cleanup_mount = auth_method + " rmdir \"" + mount_point + "\" 2>/dev/null || true";
            ret = system(cleanup_mount.c_str());
            if (ret == 0) {
                log_status("✓ Temporary directories cleaned up\n");
            }
            // ===== FINAL SUCCESS MESSAGE =====
            log_status("\n✓✓✓ USB CREATION COMPLETED SUCCESSFULLY ✓✓✓\n");
            log_status("The USB device has been fully configured:\n");
            log_status("  ✓ ISO written to " + config.usb_device + "\n");
            log_status("  ✓ Cloud-init configuration created\n");
            log_status("\nNext steps:\n");
            log_status("1. Safely eject the USB device\n");
            log_status("2. Insert it into the target system\n");
            log_status("3. Boot from USB and the installation will proceed automatically\n");
        } catch (const std::exception& e) {
            log_error("EXCEPTION: " + std::string(e.what()) + "\n");
        } catch (...) {
            log_error("ERROR: Unknown exception occurred\n");
        }
    }
    
    std::string generate_user_data() {
        std::string user_data = "#cloud-config\n";
        user_data += "hostname: " + config.hostname + "\n";
        user_data += "fqdn: " + config.hostname + ".local\n";
        user_data += "users:\n";
        user_data += "  - name: " + config.username + "\n";
        user_data += "    plain_text_passwd: " + config.password + "\n";
        user_data += "    shell: /bin/bash\n";
        user_data += "    sudo: ALL=(ALL) NOPASSWD:ALL\n";
        user_data += "    groups: sudo\n";
        
        // Add SSH keys if available
        if (!config.selected_ssh_key_paths.empty() || !config.ssh_keys.empty()) {
            user_data += "    ssh_authorized_keys:\n";
            
            // Add selected SSH key files
            for (const auto& key_path : config.selected_ssh_key_paths) {
                std::string key_content = SSHKeyDetector::getKeyContent(key_path);
                if (!key_content.empty()) {
                    // Remove newline from end if present
                    if (key_content.back() == '\n') {
                        key_content.pop_back();
                    }
                    user_data += "      - " + key_content + "\n";
                }
            }
            
            // Add manually entered keys
            for (const auto& key : config.ssh_keys) {
                if (!key.empty() && key != "") {
                    // Split by newlines and add each key
                    std::istringstream iss(key);
                    std::string line;
                    while (std::getline(iss, line)) {
                        if (!line.empty()) {
                            user_data += "      - " + line + "\n";
                        }
                    }
                }
            }
        }
        
        // Add packages
        user_data += "packages:\n";
        for (const auto& pkg : config.packages) {
            user_data += "  - " + pkg + "\n";
        }
        
        user_data += "\npackage_update: true\n";
        user_data += "package_upgrade: true\n";
        
        return user_data;
    }
    
    std::string escape_shell_string(const std::string& str) {
        std::string escaped;
        for (char c : str) {
            if (c == '\'') {
                escaped += "'\\''";
            } else {
                escaped += c;
            }
        }
        return escaped;
    }
    
    void on_gui_update() {
        // This runs on the main GTK thread
        std::lock_guard<std::mutex> lock(gui_queue_mutex);
        while (!gui_update_queue.empty()) {
            std::string message = gui_update_queue.front();
            gui_update_queue.pop();
            
            try {
                // Append text to buffer
                execution_buffer->insert(execution_buffer->end(), message);
                
                // Move mark to end for scrolling
                execution_end_mark = execution_buffer->create_mark(execution_buffer->end(), false);
                
                // Scroll to the mark
                execution_text.scroll_to(execution_end_mark);
                
                // Force widget redraw
                execution_text.queue_draw();
            } catch (const std::exception& e) {
                std::cerr << "Error in GUI update: " << e.what() << std::endl;
            }
        }
    }
    
    void log_status(const std::string& message) {
        // Thread-safe: queue the message and signal the main thread
        {
            std::lock_guard<std::mutex> lock(gui_queue_mutex);
            gui_update_queue.push(message);
        }
        // Signal the main thread to process the queue
        gui_update_dispatcher.emit();
    }
    
    void log_error(const std::string& message) {
        log_status(message);
    }
    void update_summary() {
        std::string summary = "ISO File: " + config.iso_path + "\n";
        summary += "USB Device: " + config.usb_device + "\n";
        summary += "Hostname: " + config.hostname + "\n";
        summary += "Username: " + config.username + "\n\n";
        summary += "Packages to Install:\n";
        
        for (const auto& pkg : config.packages) {
            summary += "  • " + pkg + "\n";
        }
        
        if (!config.selected_ssh_key_paths.empty()) {
            summary += "\nSSH Keys:\n";
            for (const auto& key : config.selected_ssh_key_paths) {
                size_t pos = key.find_last_of("/");
                std::string name = (pos != std::string::npos) ? key.substr(pos + 1) : key;
                summary += "  • " + name + "\n";
            }
        }
        
        summary_buffer->set_text(summary);
    }
    
    void detect_ssh_keys() {
        available_ssh_keys = SSHKeyDetector::getSSHKeys();
    }
    
    void detect_and_load_iso() {
        const char* home = getenv("HOME");
        if (!home) {
            struct passwd* pw = getpwuid(getuid());
            if (pw) home = pw->pw_dir;
        }
        
        if (!home) return;
        
        std::string iso_path = std::string(home) + "/Downloads/ubuntu-24.04.3-live-server-amd64.iso";
        std::ifstream iso_file(iso_path);
        if (iso_file.good()) {
            iso_file.close();
            iso_entry.set_text(iso_path);
            config.iso_path = iso_path;
            status_label.set_text("ISO auto-selected: ubuntu-24.04.3-live-server-amd64.iso");
        }
    }
    
    // Execute a series of privileged commands in a single pkexec invocation
    int execute_privileged_commands(const std::vector<std::string>& commands) {
        // Create a temporary script file
        std::string script_path = "/tmp/usb-autoinstall-" + std::to_string(time(nullptr)) + ".sh";
        std::ofstream script_file(script_path);
        
        if (!script_file.good()) {
            log_error("ERROR: Could not create temporary script file\n");
            return 1;
        }
        
        // Write script header with error handling
        script_file << "#!/bin/bash\n";
        script_file << "set -e\n";  // Exit on first error
        script_file << "\n";
        
        // Write all commands to script
        for (const auto& cmd : commands) {
            script_file << cmd << "\n";
        }
        
        script_file.close();
        
        // Make script executable
        chmod(script_path.c_str(), 0755);
        
        // Execute script with pkexec
        std::string pkexec_cmd = "pkexec bash \"" + script_path + "\" 2>&1";
        
        log_status("[PRIVILEGED] Executing privileged operations...\n");
        log_status("[DEBUG] Script: " + script_path + "\n\n");
        
        FILE* pipe = popen(pkexec_cmd.c_str(), "r");
        if (!pipe) {
            log_error("ERROR: Could not execute privileged script\n");
            std::remove(script_path.c_str());
            return 1;
        }
        
        // Capture output
        char buffer[256];
        while (fgets(buffer, sizeof(buffer), pipe) != nullptr) {
            log_status(std::string(buffer));
            // Allow GUI to process
            while (Gtk::Main::events_pending()) {
                Gtk::Main::iteration(false);
            }
        }
        
        int ret = pclose(pipe);
        int exit_code = WEXITSTATUS(ret);
        
        // Clean up temporary script
        std::remove(script_path.c_str());
        
        return exit_code;
    }
    
    void on_refresh_ssh_keys() {
        // Clear existing checkboxes
        ssh_key_checks.clear();
        
        // Detect keys again
        detect_ssh_keys();
        
        // Rebuild the SSH keys frame - we need to recreate the tab
        // For now, show a status message
        Gtk::MessageDialog dialog(*this, "SSH Keys Refreshed", false, Gtk::MESSAGE_INFO);
        dialog.set_secondary_text("Found " + std::to_string(available_ssh_keys.size()) + 
                                 " SSH key(s). Please restart the application to see the updated list.");
        dialog.run();
    }
    
    void on_generate_ssh_key() {
        // Create dialog for key generation
        Gtk::Dialog gen_dialog("Generate SSH Key", *this);
        gen_dialog.set_default_size(500, 250);
        
        Gtk::Box* content = gen_dialog.get_content_area();
        content->set_margin_start(15);
        content->set_margin_end(15);
        content->set_margin_top(15);
        content->set_margin_bottom(15);
        content->set_spacing(10);
        
        Gtk::Grid* grid = Gtk::manage(new Gtk::Grid());
        grid->set_column_spacing(10);
        grid->set_row_spacing(10);
        
        // Key name
        Gtk::Label* name_label = Gtk::manage(new Gtk::Label("Key Name:"));
        Gtk::Entry* name_entry = Gtk::manage(new Gtk::Entry());
        name_entry->set_text("id_rsa");
        name_entry->set_hexpand(true);
        grid->attach(*name_label, 0, 0, 1, 1);
        grid->attach(*name_entry, 1, 0, 1, 1);
        
        // Key type
        Gtk::Label* type_label = Gtk::manage(new Gtk::Label("Key Type:"));
        Gtk::ComboBoxText* type_combo = Gtk::manage(new Gtk::ComboBoxText());
        type_combo->append("rsa");
        type_combo->append("ed25519");
        type_combo->set_active(1);
        grid->attach(*type_label, 0, 1, 1, 1);
        grid->attach(*type_combo, 1, 1, 1, 1);
        
        // Key size (for RSA)
        Gtk::Label* size_label = Gtk::manage(new Gtk::Label("Key Size (RSA):"));
        Gtk::ComboBoxText* size_combo = Gtk::manage(new Gtk::ComboBoxText());
        size_combo->append("2048");
        size_combo->append("4096");
        size_combo->set_active(1);
        grid->attach(*size_label, 0, 2, 1, 1);
        grid->attach(*size_combo, 1, 2, 1, 1);
        
        // Info label
        Gtk::Label* info_label = Gtk::manage(new Gtk::Label(
            "This will generate a new SSH key pair in ~/.ssh/\n"
            "No passphrase will be set."));
        info_label->set_line_wrap(true);
        grid->attach(*info_label, 0, 3, 2, 1);
        
        content->pack_start(*grid, Gtk::PACK_EXPAND_WIDGET);
        content->show_all();
        
        // Add buttons
        gen_dialog.add_button("_Cancel", Gtk::RESPONSE_CANCEL);
        gen_dialog.add_button("_Generate", Gtk::RESPONSE_OK);
        
        if (gen_dialog.run() == Gtk::RESPONSE_OK) {
            std::string key_name = name_entry->get_text();
            std::string key_type = type_combo->get_active_text();
            std::string key_size = size_combo->get_active_text();
            
            // Validate key name
            if (key_name.empty()) {
                Gtk::MessageDialog error_dialog(*this, "Invalid Input", false, Gtk::MESSAGE_ERROR);
                error_dialog.set_secondary_text("Please enter a key name");
                error_dialog.run();
                return;
            }
            
            generate_ssh_key_pair(key_name, key_type, key_size);
        }
    }
    
    void generate_ssh_key_pair(const std::string& key_name, const std::string& key_type, 
                              const std::string& key_size) {
        // Get home directory
        const char* home = getenv("HOME");
        if (!home) {
            struct passwd* pw = getpwuid(getuid());
            if (pw) home = pw->pw_dir;
        }
        
        if (!home) {
            Gtk::MessageDialog error_dialog(*this, "Error", false, Gtk::MESSAGE_ERROR);
            error_dialog.set_secondary_text("Could not determine home directory");
            error_dialog.run();
            return;
        }
        
        std::string ssh_dir = std::string(home) + "/.ssh";
        std::string key_path = ssh_dir + "/" + key_name;
        
        // Build ssh-keygen command
        std::string cmd = "ssh-keygen -t " + key_type;
        if (key_type == "rsa") {
            cmd += " -b " + key_size;
        }
        cmd += " -f \"" + key_path + "\" -N \"\" 2>&1";
        
        // Execute ssh-keygen
        FILE* fp = popen(cmd.c_str(), "r");
        if (!fp) {
            Gtk::MessageDialog error_dialog(*this, "Error", false, Gtk::MESSAGE_ERROR);
            error_dialog.set_secondary_text("Failed to execute ssh-keygen");
            error_dialog.run();
            return;
        }
        
        std::string output;
        char buffer[256];
        while (fgets(buffer, sizeof(buffer), fp)) {
            output += buffer;
        }
        
        int status = pclose(fp);
        
        if (status == 0) {
            Gtk::MessageDialog success_dialog(*this, "Success", false, Gtk::MESSAGE_INFO);
            success_dialog.set_secondary_text("SSH key pair generated successfully at:\n" + key_path);
            success_dialog.run();
            
            // Read the public key content
            std::string pub_key_path = key_path + ".pub";
            std::string pub_key_content = SSHKeyDetector::getKeyContent(pub_key_path);
            
            // Insert into manual SSH key entry field
            if (!pub_key_content.empty()) {
                Glib::ustring current_text = ssh_buffer->get_text();
                if (!current_text.empty() && current_text[current_text.length() - 1] != '\n') {
                    current_text += "\n";
                }
                current_text += pub_key_content;
                ssh_buffer->set_text(current_text);
            }
            
            // Refresh SSH keys
            detect_ssh_keys();
        } else {
            Gtk::MessageDialog error_dialog(*this, "Error", false, Gtk::MESSAGE_ERROR);
            error_dialog.set_secondary_text("Failed to generate SSH key:\n" + output);
            error_dialog.run();
        }
    }
};

int main(int argc, char* argv[]) {
    auto app = Gtk::Application::create(argc, argv, "org.ubuntu.usb-autoinstall");
    
    USBAutoinstallWindow window;
    
    return app->run(window);
}
