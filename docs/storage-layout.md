# Removable storage layout

The FAT32 card mounts at `/sdcard`. Firmware never formats the card
automatically; a missing, unsupported, or damaged card must not prevent the
panel UI from starting.

```text
/sdcard/
├── config/                  # reserved for future file-based onboarding/import
├── cameras/
│   └── snapshots/
│       ├── <camera-id>/     # timestamped JPEG snapshots (640x360)
│       └── <camera-id>-thumb/  # matching 320x180 grid thumbnails
├── albums/                  # reserved for user-selected images
└── cache/
    └── monitoring/          # reserved for bounded offline telemetry cache
```

Camera capture IDs use UTC `YYYYMMDDTHHMMSSZ` names. Snapshot writes are
streamed to a `.part` file, checked for JPEG start/end markers, and renamed
after completion. Each image is limited to 512 KiB, and each camera keeps at
most 16 completed JPEGs, pruning the oldest timestamped file first. Storage
functions must run outside the LVGL task.

Small device settings remain in internal NVS. The `config` directory is only a
reserved location for future import or onboarding files; firmware does not
read configuration from the card yet.
