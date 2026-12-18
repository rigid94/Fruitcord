# build.ps1 [make arguments] - run make for this app in Docker (clang + the PS5 payload SDK v0.50).
#   .\build.ps1                 build\fruitcord.elf
#   .\build.ps1 release         build\install-fruitcord.elf
#   .\build.ps1 dist            build\dist\fruitcord.elf, the file attached to a release
#   .\build.ps1 test            the PC tests
#   .\build.ps1 send PS5=<ip>   send build\fruitcord.elf to the console's ELF loader
# Docker Desktop must be running. The app builds against FruitBasket's SDK: clone FruitBasket v0.3.3 next to this
# folder (..\FruitBasket), or set $env:FRUITBASKET to where it is.
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$fb = if ($env:FRUITBASKET) { $env:FRUITBASKET } else { Join-Path $here '..\FruitBasket' }
if (-not (Test-Path (Join-Path $fb 'sdk\app.mk'))) {
    throw "FruitBasket not found at $fb. Run: git clone --branch v0.3.3 https://github.com/hadobedo/FruitBasket `"$fb`""
}
$fb = (Resolve-Path $fb).Path
$image = 'fruitbasket-build:0.50'
docker image inspect $image *> $null
if ($LASTEXITCODE -ne 0) {
    docker build -t $image $here
    if ($LASTEXITCODE -ne 0) { throw 'building the build image failed' }
}
docker run --rm -v "${here}:/src/Fruitcord" -v "${fb}:/src/FruitBasket" -w /src/Fruitcord $image make @args
if ($LASTEXITCODE -ne 0) { throw 'the build failed' }
