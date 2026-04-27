#!/bin/bash
# This script sets up the Python environment for running simpleperf tests directly,
# without using atest. It should be SOURCED, not executed.
# Usage: source ./setup_test_env.sh
# Get the directory where this script is located
SCRIPT_DIR="$( cd "$( dirname "${BASH_SOURCE[0]}" )" && pwd )"
if [[ "${1:-}" == "clean" ]]; then
    printf "Cleaning up existing virtual environment...\n"
    rm -rf "$SCRIPT_DIR/venv"
fi

printf "Creating virtual environment in $SCRIPT_DIR/venv if it doesn't exist...\n"
if [[ ! -d "$SCRIPT_DIR/venv" ]]; then
    python3 -m venv "$SCRIPT_DIR/venv"
fi

printf "Activating virtual environment...\n"
source "$SCRIPT_DIR/venv/bin/activate"

printf "Installing required Python packages...\n"
pip install -r "$SCRIPT_DIR/requirements.txt"

# Add scripts directory and its parent to PYTHONPATH
export PYTHONPATH="$SCRIPT_DIR:$(dirname "$SCRIPT_DIR"):${PYTHONPATH:-}"
printf "Environment set up successfully!\n"
printf "PYTHONPATH is now: $PYTHONPATH\n"
printf "\n"

printf "You can now run tests directly. Examples:\n"
printf "python3 $SCRIPT_DIR/test/test.py\n"
