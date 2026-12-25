# Bundled last-resort face

`lmroman10-regular.otf` is Latin Modern Roman 10 Regular, by B. Jackowski and
J. M. Nowacki / the GUST e-foundry, under the **GUST Font License** (a free,
LPPL-based license that permits redistribution):
http://www.gust.org.pl/fonts/licenses/GUST-FONT-LICENSE.txt

It is a build-time fallback for hosts that find no proportional Latin font on
the system (Manito uses it via `MANITO_BUNDLED_FONT`). The bold/italic faces and
`latinmodern-math.otf` that sat next to it in `tools/atlas_gen/fonts/` were inputs
of the retired MSDF baker; they remain in git history under the tag `mtsdf-final`.
