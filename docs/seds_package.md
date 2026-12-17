# Firmware packages (.seds)

A `.seds` file holds everything one release installs on a board: the application
for every slot and the bootloader. The format is the same for every board; the
name of the board is inside. Update tools pick what the board needs, so nobody
has to choose a slot or know whether the bootloader changed.

It is a ZIP archive with `manifest.json` and the files it names:

```json
{
  "format": 1,
  "board": "H7-Prototype",
  "app_version": "1.2.3",
  "bootloader_version": 5,
  "images": {"A": "slotA.launchcore.img", "B": "slotB.launchcore.img"},
  "slot_base": {"A": "0x90040000", "B": "0x91040000"},
  "bootloader_bundle": "bootloader.lcbundle",
  "signed": true,
  "sha256": {"slotA.launchcore.img": "...", "...": "..."}
}
```

`images` has one entry on a board with a single slot. `bootloader_bundle` and
`bootloader_version` are there only when the package has a bootloader.

```sh
tools/seds_package.py make --board H7-Prototype --image A=a.launchcore.img \
    --image B=b.launchcore.img --bootloader-bundle boot.lcbundle --output fw.seds
tools/seds_package.py show fw.seds
```

## What a tool must do

1. Refuse an unknown `format`, a `board` that is not the connected one, and any
   file that does not match its `sha256`.
2. Send the image whose slot base is the board's target slot.
3. Send the bootloader too when the package has a newer one than the board runs
   **and** the board can run it: one linked for RAM needs a board with two
   bootloader copies, one linked for internal flash a board without
   (`docs/two_bootloader_copies.md`). Otherwise leave it out and say why.

The checks in a tool are for clear messages. What protects the board are the
signatures on the images and on the bootloader, which the board checks itself.
The board never sees the archive: the tool sends it the parts.

Over the recovery link, `launchcore_recover.py` and `launchcore_flash.py` take a
`.seds` file wherever they take an image, and install slot A from it.
