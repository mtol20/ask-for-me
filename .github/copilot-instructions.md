# AI Copilot Instructions for Linux USB Autoinstall Creator

## Project Overview
A native C++ GTK3 GUI application that creates unattended Linux USB installation media with cloud-init integration. Enables automated server deployments with custom hostnames, users, SSH keys, and packages.

## Architecture

### Core Components
- **`create-usb-autoinstall.cpp`** (1574 lines): Single-file monolithic C++ application with these key classes:
  - `Config`: Central data model holding ISO path, USB device, hostname, username, encrypted password, packages, and SSH keys
  - `USBDetector`: Detects removable USB devices via `lsblk` command parsing
  - `PasswordHasher`: Encrypts passwords using SHA-512 crypt
  - `SSHKeyDetector`: Scans `~/.ssh/` for public key files, extracts key type and fingerprint
  - `USBAutoinstallWindow`: GTK3 main window with 4 tabbed workflows

### UI Flow (Notebook Tabs)
1. **Basic Configuration**: ISO selection (with Downloads auto-detect), USB device combo, hostname
2. **User & SSH Configuration**: Username, password entry, manual SSH key paste
3. **Packages**: Checkboxes for common packages (openssh-server, curl, wget)
4. **Review & Execute**: Configuration summary, progress display, execution status log

### Data Flow
```
User Input (GUI)
  ↓
Config object updated
  ↓
Validation check (ISO exists, USB selected)
  ↓
create_usb() spawned in separate thread
  ↓
generate_user_data() creates cloud-init YAML
  ↓
Privileged operations via pkexec (USB mount, file write, sync)
  ↓
GUI updates via Glib::Dispatcher (thread-safe queue)
```

## Critical Workflows

### Building
```bash
./build.sh  # Single command, auto-installs libgtkmm-3.0-dev if needed
# OR manually:
g++ -std=c++17 -O3 -o create-usb-autoinstall create-usb-autoinstall.cpp \
    $(pkg-config --cflags --libs gtkmm-3.0) -lstdc++fs
```

### Running
```bash
./create-usb-autoinstall  # Executes compiled binary
```

### Key Execution Sequence
1. **USB Device Detection** (`detect_usb_devices()`): Calls `lsblk -dn -o NAME,RM,SIZE,MODEL`, filters for removable (RM=1)
2. **ISO Auto-Detection** (`detect_and_load_iso()`): Searches for `~/Downloads/ubuntu-24.04.3-live-server-amd64.iso`
3. **SSH Key Discovery** (`detect_ssh_keys()`): Scans `~/.ssh/*.pub`, extracts type via grep patterns, gets fingerprint from `ssh-keygen -lf`
4. **USB Creation** (`create_usb()`): 
   - Validates ISO and USB device existence
   - Erases USB with `dd if=/dev/zero` via privileged commands
   - **SINGLE pkexec call** containing:
     - `dd` to write ISO
     - Wait for partition to appear
     - Mount USB
     - Create cloud-init `/nocloud/` directory with `user-data` and `meta-data` files
     - Sync filesystem
     - Unmount USB
   - Final unprivileged verification

## Project-Specific Patterns

### Threading Model
- Main thread runs GTK3 event loop
- `create_usb()` executes in detached std::thread to prevent GUI blocking
- Thread-safe logging via `Glib::Dispatcher` + mutex-protected `gui_update_queue`
- Pattern: Queue message → emit signal → main thread processes in `on_gui_update()`

### Privilege Elevation - SINGLE PKEXEC CALL OPTIMIZATION
- Uses `pkexec` (PolicyKit) for user-friendly authentication prompts
- **Critical architecture**: ALL privileged operations are batched into a SINGLE comprehensive bash script
- Pattern: Build single script containing unmount → erase → dd → mount → cloud-init setup → sync → unmount
- Execute once with `pkexec bash script.sh` to prompt user only once
- All file writing uses `printf` with `escape_shell_string()` to safely handle cloud-init YAML with special characters
- This eliminates multiple password prompts that would occur from separate pkexec calls

### Cloud-Init Configuration
- Generated as YAML in `generate_user_data()` (plain text, no external templates)
- Placed in `/nocloud/` mount point (cloud-init NoCloud datasource expects this)
- Includes: hostname, fqdn, user creation with sudo access, SSH key injection, package list
- Password stored in plain text in user-data (encrypted during system boot by cloud-init)

### Shell String Escaping
- Custom `escape_shell_string()` handles single quotes by replacing `'` with `'\''`
- Used for all user-provided values embedded in shell commands to prevent injection

### Error Handling Pattern
- Validates device existence and file accessibility before privileged operations
- Retries mount/unmount with configurable delays (sleep 1 second, up to 5 attempts)
- Captures exit codes from `system()` calls and logs warnings if non-zero
- Continues execution on non-critical failures (e.g., mount failure falls back to skipping cloud-init)

## Integration Points

### External Dependencies
- **GTK3** (`libgtkmm-3.0`): GUI framework
- **System tools**: `lsblk`, `parted`, `dd`, `mount`, `umount`, `ssh-keygen`, `sync`
- **PolicyKit (`pkexec`)**: Privilege elevation
- **cloud-init**: Target system configuration (not bundled; assumed on ISO)

### Key Files Referenced
- `~/.ssh/*.pub`: SSH public keys for key detection
- `~/Downloads/`: Auto-search location for Ubuntu ISO
- `/tmp/usb-mount-*`: Temporary mount point (cleaned up)
- USB device: `/dev/sdX` or `/dev/nvmeXnXpX` (detected from `/proc/mounts`)

## Common Modifications

### Adding New Packages
Modify `Config::packages` default initialization and `create_packages_tab()` checkbox creation.

### Changing Default Hostname
Edit `Config::hostname` initialization (currently "ubuntu").

### Supporting New Key Types
Add SSH type detection in `SSHKeyDetector::getSSHKeys()` (currently: RSA, ED25519, ECDSA).

### Customizing Cloud-Init
Extend `generate_user_data()` YAML generation (e.g., add `runcmd:`, `write_files:`, `bootcmd:`).

## Testing Notes
- GUI is non-blocking during execution; progress displays in real-time
- Requires real USB device to test full flow (recommend testing in VM with USB passthrough)
- `lsblk` output parsing is shell-dependent; test with different Linux distributions
- Password hashing uses `crypt()` which requires `#include <crypt.h>` and `-lcrypt` link flag
