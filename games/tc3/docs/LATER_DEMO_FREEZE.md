# Later P2 rock shot freeze — 2026-11-10

The user observed a frozen companion leaning from behind rock. Window responsiveness and host VSync kept advancing, but guest thread status5/PC10A2A0 proved the main game thread had stopped. Error: missing indirect-call target10A2A0 from JALR18E49C. Last VIF1Starts2946; first stopped log~234.21s. logs/live_shadow_boundary.*.

Verified original callback10A2A0 is a leaf ending10A2DC/JR RA plus delay slot. It reads optional actor settings, stores two gp-relative halfwords (or defaults32), and returns actor state22. Added explicit recompilation entry in config/overrides.toml; regenerated config and original code, no return stub. Generated registration now maps10A2A0 to entry_10a2a0_0x10a2f0. Filename suffix reflects end address. Rebuild logs/build_10a2a0.log, exe42729472 bytes/2026-11-10 19:41:28 local.

First replay stopped~43s at separate event-frame32MiB limit. Same-build retry passed it, then passed VIF1Starts2978 at228.18s with active thread/status1 and>=3000 Vulkan submissions. No missing callback/backend disable at that check. Logs/live_actor_callback_retry.*, PID22948 at launch; check current state. User CONFIRMED the scene now advances past the P2 shot, then requested better performance. Standard16:left/17:cross/25:start script. Existing shadow history and VSQI bone fixes retained.

If journal capacity recurs, measure event types/counts/tick boundaries rather than raising limits blindly. Player-head fade, low frame rate, field presentation and injected overlay validation warning remain separate. Never infer moving game from responsive window or host VSync ticks alone. No downloads/commits/publishing.
