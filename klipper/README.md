# Klipper setup: moved

The Klipper side of LaneTag Hub (the IFS driver `ifs.py`, AFC's IFS unit
`AFC_IFS.py` and an installer) is its own repository now:

**[lanetag-hub-klipper](https://github.com/DIEHARDave/lanetag-hub-klipper)**

```sh
cd ~ && git clone https://github.com/DIEHARDave/lanetag-hub-klipper
~/lanetag-hub-klipper/install.sh
```

On Zmod and Kiln OS it sets up their own AFC plugin (zmod_afc_full,
KILN_AFC) instead.
