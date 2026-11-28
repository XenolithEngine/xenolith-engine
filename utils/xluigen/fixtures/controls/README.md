# Generated control corpus

Open [controls.html](controls.html) directly in a browser. The product includes
panels, a single rich-text run, buttons/links, text/password/multiline/numeric
fields, a checkbox, a Select with styled options, scrolling, SVG/raster images
and a declared extension factory. The host supplies that factory.

`product.css` exercises absolute, flex and grid boxes, percentage content-box bases,
inline inheritance, control states and paint order independent of source order.
Review CSS normalizes browser box sizing and native controls; it never ships in
C++ output. Native control chrome differs from browser control chrome.

`RobotoFlex.ttf` is the face already embedded in the engine's font sources,
extracted without modification. `FixtureSans` is its project family name.
The [font licence](FONT-LICENSE.txt) reproduces the face's copyright metadata and
[SIL Open Font License](https://raw.githubusercontent.com/googlefonts/roboto-flex/main/OFL.txt).
`icon.svg` is a local fixture; `raster.png` copies the engine test window icon.

Run the native and Chromium comparison commands in [xluigen](../../README.md).
They use the same face, density 1, and 1024×600 / 1280×720; source boxes have a
one-unit tolerance, while text must shape and fit. The native console check also
exercises disposal, typed lookup, strict UTF-16 maxlength and dynamic option styles.

Sources: [engine embedded face](../../../../stappler/font/SPFont-RobotoFlex-VariableFont.ttf.cc),
[Roboto Flex licence](https://raw.githubusercontent.com/googlefonts/roboto-flex/main/OFL.txt),
[window icon](../../../../tests/window/icons/app-icon.png).
