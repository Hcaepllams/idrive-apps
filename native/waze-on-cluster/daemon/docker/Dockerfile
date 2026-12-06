# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Robert Nisipeanu
# The daemons' build image: the toolchain rust-toolchain.toml pins, by
# digest, with the head unit's target (static, musl) and the components the
# file names. make target tags it by this file's checksum.
FROM rust:1.90.0-bookworm@sha256:3914072ca0c3b8aad871db9169a651ccfce30cf58303e5d6f2db16d1d8a7e58f
RUN rustup target add x86_64-unknown-linux-musl && rustup component add clippy && chmod -R a+rwX /usr/local/rustup /usr/local/cargo
