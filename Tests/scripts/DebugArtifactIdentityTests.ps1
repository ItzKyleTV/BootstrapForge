param([string]$Graph,[string]$Cli,[string]$Evidence,[string]$CMake)
$ErrorActionPreference='Stop';$enc=[Text.UTF8Encoding]::new($false)
$root=(Join-Path $env:LOCALAPPDATA ('bf-debug-identity-'+[Guid]::NewGuid().ToString('N'))).Replace('\','/')
$Evidence=Join-Path $Evidence ([Guid]::NewGuid().ToString("N"));New-Item -ItemType Directory $root,$Evidence|Out-Null
function A($c,$m){if(!$c){throw $m}}
function Digest($p){$x=& $Cli stat --workspace $root --path $p --hash --json|ConvertFrom-Json;A ($LASTEXITCODE -eq 0 -and $x.file.blake3) "digest $p";$x.file.blake3}
function Ref($p){[ordered]@{path=$p;blake3=(Digest $p)}}
function Verify($name,$exe,$pdb,$status,$code=0,$stale=$false){
 $m=[ordered]@{format='debug-artifact-identity-selection-v1';workspace=$root.ToLowerInvariant();image=(Ref $exe);pdb=(Ref $pdb)}
 if($stale){$m.pdb.blake3='1'*64}
 $path="$name-selection.json";[IO.File]::WriteAllText("$root/$path",($m|ConvertTo-Json -Depth 10 -Compress),$enc)
 $raw=[string](& $Graph --verify-debug-identity --workspace $root --manifest $path --expect-manifest (Digest $path));$rc=$LASTEXITCODE
 [IO.File]::WriteAllText("$root/$name-result.json",$raw,$enc);$r=$raw|ConvertFrom-Json
 A ($rc -eq $code) "$name exit=$rc $raw"
 if(!$code){A ($r.status -eq $status -and $r.freshEndpointChecks -eq 2 -and !$r.debuggerCompatibilityVerified -and !$r.cacheReuseAuthorized -and !$r.workspaceChanged) "$name status $raw"}
 else{A ($r.reason -eq $status) "$name refusal $raw"}
 $r
}
$prior=$root
$cm=@"
cmake_minimum_required(VERSION 3.28)
project(IdentityFixture LANGUAGES CXX)
add_executable(A main.cpp)
target_compile_options(A PRIVATE /Zi)
target_link_options(A PRIVATE /DEBUG /INCREMENTAL:NO)
"@
[IO.File]::WriteAllText("$root/CMakeLists.txt",$cm,$enc)
foreach($tree in @('build','fresh-0')){
 $value=if($tree -eq 'build'){17}else{23}
 [IO.File]::WriteAllText("$root/main.cpp","int main(){return $value;}",$enc)
 $ErrorActionPreference='Continue';& $CMake -S $root -B "$root/$tree" -G 'Visual Studio 17 2022' -A x64 *> "$Evidence/$tree-configure.log";$rc=$LASTEXITCODE;$ErrorActionPreference='Stop';A ($rc -eq 0) 'configure'
 foreach($cfg in @('Release','Debug')){
  $ErrorActionPreference='Continue';& $CMake --build "$root/$tree" --config $cfg --target A --parallel 2 *> "$Evidence/$tree-$cfg-build.log";$rc=$LASTEXITCODE;$ErrorActionPreference='Stop';A ($rc -eq 0) 'build'
  & "$root/$tree/$cfg/A.exe";A ($LASTEXITCODE -eq $value) 'semantic output'
 }
}
foreach($cfg in @('Release','Debug')){
 Copy-Item "$prior/build/$cfg/A.exe" "$root/$cfg.exe";Copy-Item "$prior/build/$cfg/A.pdb" "$root/$cfg.pdb"
 Copy-Item "$prior/fresh-0/$cfg/A.exe" "$root/$cfg-old.exe";Copy-Item "$prior/fresh-0/$cfg/A.pdb" "$root/$cfg-old.pdb"
 Copy-Item "$prior/build/A.dir/$cfg/vc143.pdb" "$root/$cfg-compiler.pdb"
 $r=Verify "$cfg-match" "$cfg.exe" "$cfg.pdb" identity_matched
 $r=Verify "$cfg-old-match" "$cfg-old.exe" "$cfg-old.pdb" identity_matched
 $r=Verify "$cfg-old-mismatch" "$cfg.exe" "$cfg-old.pdb" identity_mismatch
 $r=Verify "$cfg-compiler-mismatch" "$cfg.exe" "$cfg-compiler.pdb" identity_mismatch
}
$r=Verify cross-config Release.exe Debug.pdb identity_mismatch
$r=Verify stale-digest Release.exe Release.pdb debug_identity_reference_changed 2 $true
[IO.File]::WriteAllBytes("$root/truncated.pdb",[byte[]](1,2,3,4))
$r=Verify truncated Release.exe truncated.pdb debug_identity_bounds 2
[IO.File]::WriteAllBytes("$root/malformed.exe",[byte[]](1,2,3,4))
$r=Verify malformed malformed.exe Release.pdb debug_identity_pe 2
Get-ChildItem $root -File|Copy-Item -Destination $Evidence
"identity fixture=$root; matches=4 mismatches=5 refusals=3"
