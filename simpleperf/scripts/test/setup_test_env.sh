#!/bin/bash
# This script sets up the Python environment for running simpleperf tests directly,
# without using atest. It should be SOURCED, not executed.
# Usage: source ./setup_test_env.sh

# Ensure the user doesn't accidentally execute it.
if [[ "${BASH_SOURCE[0]}" == "${0}" ]]; then
  printf "Error: This script must be sourced, not executed.\n" >&2
  printf "Please run: source %s\n" "$0" >&2
  exit 1
fi

# Get the directory where this script is located
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [[ "${1:-}" == "clean" ]]; then
  printf "Cleaning up existing virtual environment...\n"
  rm -rf "$SCRIPT_DIR/venv"
fi

printf "Creating virtual environment in $SCRIPT_DIR/venv if it doesn't exist...\n"
if [[ ! -d "$SCRIPT_DIR/venv" ]]; then
  if command -v python3 &>/dev/null; then
    python3 -m venv "$SCRIPT_DIR/venv" || {
      printf "Error: Failed to create venv.\n" >&2
      return 1
    }
  else
    python -m venv "$SCRIPT_DIR/venv" || {
      printf "Error: Failed to create venv.\n" >&2
      return 1
    }
  fi
fi

printf "Activating virtual environment...\n"
# Locate the appropriate activation path
if [[ -f "$SCRIPT_DIR/venv/bin/activate" ]]; then
  VENV_ACTIVATE="$SCRIPT_DIR/venv/bin/activate"
elif [[ -f "$SCRIPT_DIR/venv/Scripts/activate" ]]; then
  # This is so the script works on MinGW
  VENV_ACTIVATE="$SCRIPT_DIR/venv/Scripts/activate"
else
  printf "Error: Virtual environment activation script not found.\n" >&2
  return 1
fi

source "$VENV_ACTIVATE" || {
  printf "Error: Failed to activate virtual environment.\n" >&2
  return 1
}

# 5. File Existence: Make sure requirements.txt is actually there before trying to install.
if [[ -f "$SCRIPT_DIR/requirements.txt" ]]; then
  printf "Installing required Python packages...\n"
  python -m pip install -r "$SCRIPT_DIR/requirements.txt" || {
    printf "Error: Pip install failed.\n" >&2
    return 1
  }
else
  printf "Notice: No requirements.txt found. Skipping package installation.\n"
fi

# Add scripts directory and its parent to PYTHONPATH
export PYTHONPATH="$SCRIPT_DIR:$(dirname "$SCRIPT_DIR"):${PYTHONPATH:-}"

printf "\nEnvironment set up successfully!\n"
printf "PYTHONPATH is now: $PYTHONPATH\n\n"

printf "You can now run tests directly. Examples:\n"
printf "python $SCRIPT_DIR/test.py\n"
