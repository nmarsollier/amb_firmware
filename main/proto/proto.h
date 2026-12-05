#pragma once

/*
 * AMB CSV wire protocol (PROTO01) — public entry point.
 *
 * A positional CSV line protocol (proto=2, device_type=1 accessories,
 * device_id="amb") carried over USB CDC-ACM.  proto_init() must be called after
 * usb_cdc_init(): it wires the CDC receive stream to the CSV line parser and
 * installs the connect/disconnect callbacks.  See docs/PROTO01_SPECIFICATION.md
 * for the wire contract.
 */
void proto_init(void);
