# DMG window

What Finder shows when the macOS DMG is opened: Zan on the left, Applications on the right, the zan.bz cat between them.
`package-mac.mjs` copies both files into the image as they are.

- `background.tiff`: a 1200×760 pt canvas, 1x (72 dpi) and 2x (144 dpi). The picture sits in the top left 660×330 pt; the
  cream below and beside it fills the rest of the window, also when the user makes it larger. Made with
  `tiffutil -cathidpicheck bg@1x.png bg@2x.png -out raw.tiff && tiffutil -lzw raw.tiff -out background.tiff`.
  The cat is `site/public/cat.js` rendered to a still. Finder shows one picture in every system language, so the text is English.
- `DS_Store`: 660×441 window, tall enough for the whole picture when Finder is set to always show its tab and path bars;
  128 pt icons at (112,160) and (548,160). Written with `dmgbuild`, then without its `pBBk` record: that bookmark names one
  exact image, and with it Finder shows a white window for every other DMG. The alias left in `icvp` finds `.background.tiff`
  on the volume named `Zan`.

After changing either file, open the built DMG in Finder in light and dark mode.
