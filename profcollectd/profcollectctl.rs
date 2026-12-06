//
// Copyright (C) 2020 The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//

//! Command to control profcollectd behaviour.

use anyhow::{Context, Result};
use clap::{Args, Parser, Subcommand};
use flags_rust::GetServerConfigurableFlag;
use rustutils::android::system_properties;

#[derive(Parser)]
#[command(about = "Command interface for profcollectd", long_about = None)]
struct Cli {
    #[command(subcommand)]
    command: Commands,
}

#[derive(Subcommand)]
enum Commands {
    /// Request a one-off system-wide trace.
    Trace(TraceArgs),
    /// Request a one-off app trace.
    TraceApp(TraceAppArgs),
    /// Convert traces to perf profiles.
    Process(ProcessArgs),
    /// Create a report containing all profiles.
    Report(ReportArgs),
    /// Clear all local data and reset the state.
    Reset,
    /// Set property for profcollectd.
    SetProperty,
    /// Dump property configurations for profcollectd.
    DumpProperty,
}

#[derive(Args)]
struct TraceArgs {
    #[arg(short = 't', long = "tag", default_value_t = String::from("manual"))]
    tag: String,
    #[arg(short = 'd', long = "duration", default_value_t = 1000)]
    duration_ms: i32,
    #[arg(short = 'u', long, default_value_t = 0)]
    user: i32,
}

#[derive(Args)]
struct TraceAppArgs {
    package_name: String,
    #[arg(short = 'u', long, default_value_t = 0)]
    user: i32,
    #[arg(short = 't', long = "tag", default_value_t = String::from("manual"))]
    tag: String,
    #[arg(short = 'd', long = "duration", default_value_t = 1000)]
    duration_ms: i32,
}

#[derive(Args)]
struct ProcessArgs {
    #[arg(short = 'u', long, default_value_t = 0)]
    user: i32,
}

#[derive(Args)]
struct ReportArgs {
    #[arg(short = 'u', long, default_value_t = 0)]
    user: i32,
}

fn main() -> Result<()> {
    libprofcollectd::init_logging();

    let cli = Cli::parse();
    match &cli.command {
        Commands::Trace(TraceArgs { tag, duration_ms, user }) => {
            println!("Performing system-wide trace for user {}", user);
            let path = libprofcollectd::trace_system(tag, *user, *duration_ms)
                .context("Failed to trace.")?;
            println!("Trace created at: {}", &path);
        }
        Commands::TraceApp(TraceAppArgs { package_name, user, tag, duration_ms }) => {
            println!("Performing app trace for {} (user {})", package_name, user);
            let path = libprofcollectd::trace_app(tag, package_name, *user, *duration_ms)
                .context("Failed to trace app.")?;
            println!("Trace created at: {}", &path);
        }
        Commands::Process(ProcessArgs { user }) => {
            println!("Processing traces for user {}", user);
            libprofcollectd::process(&[*user]).context("Failed to process traces.")?;
        }
        Commands::Report(ReportArgs { user }) => {
            println!("Creating profile report for user {}", user);
            let path =
                libprofcollectd::report(&[*user]).context("Failed to create profile report.")?;
            println!("Report created at: {}", &path);
        }
        Commands::Reset => {
            libprofcollectd::reset();
            println!("Reset done.");
        }
        Commands::SetProperty => {
            libprofcollectd::write_config_to_properties()
                .context("Failed to write config to properties.")?;
        }
        Commands::DumpProperty => {
            let curr_value =
                system_properties::read("persist.profcollectd.enabled")?.unwrap_or("".to_string());
            let config_value =
                GetServerConfigurableFlag("profcollect_native_boot", "enabled", "false");
            println!("persist.profcollectd.enabled={}", curr_value);
            println!("Device config profcollect_native_boot.enabled={}", config_value);
        }
    }
    Ok(())
}
