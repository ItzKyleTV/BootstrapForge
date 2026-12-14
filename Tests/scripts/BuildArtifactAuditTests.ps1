param([string]$Graph,[string]$Cli,[string]$CMake,[string]$Capture,[string]$Evidence)
$ErrorActionPreference='Stop';$enc=[Text.UTF8Encoding]::new($false);$nl=[char]10
$root=(Join-Path $env:LOCALAPPDATA ('bf-artifact-'+[Guid]::NewGuid().ToString('N'))).Replace('\','/')
$Evidence=Join-Path $Evidence ([Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory "$root/src","$root/include","$root/state",$Evidence|Out-Null
"artifact fixture=$root evidence=$Evidence"
function A($c,$m){if(!$c){throw $m}}
function Raw($p,$s){[IO.File]::WriteAllText("$root/$p",[string]$s,$enc)}
function Save($p,$v){Raw $p ($v|ConvertTo-Json -Depth 30 -Compress)}
function Digest($p,$w=$root){$x=& $Cli stat --workspace $w --path $p --hash --json|ConvertFrom-Json;A ($LASTEXITCODE -eq 0 -and $x.file.blake3) "hash $w $p";$x.file.blake3}
function ToolHash($p){Digest (Split-Path $p -Leaf) (Split-Path $p)}
function Ref($p){[ordered]@{path=$p;blake3=(Digest $p)}}
function Build($tree,$cfg,$name,$rebuild=$false){
 $sw=[Diagnostics.Stopwatch]::StartNew()
 $buildArgs=@("--build","$root/$tree","--config",$cfg,"--target","A","--parallel","2");if($rebuild){$buildArgs+= "--clean-first"};$ErrorActionPreference='Continue';& $CMake @buildArgs *> "$root/state/$name-build.log";$rc=$LASTEXITCODE;$sw.Stop();$ErrorActionPreference='Stop'
 A ($rc -eq 0) "build $name"
 $ct=Join-Path (Split-Path $CMake) ctest.exe
 & $ct --test-dir "$root/$tree" -C $cfg --output-on-failure *> "$root/state/$name-test.log";A ($LASTEXITCODE -eq 0) "test $name"
 $v=[string](& "$root/$tree/$cfg/A.exe");A ($LASTEXITCODE -eq 0) 'execute fixture'
 [pscustomobject]@{wallMs=$sw.Elapsed.TotalMilliseconds;value=$v}
}
function Configure($tree){
 New-Item -ItemType Directory "$root/$tree/.cmake/api/v1/query"|Out-Null
 Raw "$tree/.cmake/api/v1/query/codemodel-v2" ''
 & $CMake -S $root -B "$root/$tree" -G 'Visual Studio 17 2022' -A x64 *> "$root/state/$tree-configure.log"
 A ($LASTEXITCODE -eq 0) 'configure'
}
$cm=@'
cmake_minimum_required(VERSION 3.28)
project(ArtifactFixture LANGUAGES CXX)
enable_testing()
include("CAPTURE_PATH")
add_executable(A src/main.cpp src/value.cpp)
target_include_directories(A PRIVATE include)
target_compile_features(A PRIVATE cxx_std_23)
target_compile_options(A PRIVATE /Zi)
target_link_options(A PRIVATE /DEBUG /INCREMENTAL:NO)
bootstrapforge_capture_dependencies(A)
add_test(NAME ATest COMMAND A)
'@
Raw CMakeLists.txt ($cm.Replace('CAPTURE_PATH',$Capture.Replace('\','/')))
Raw src/main.cpp (('#include <cstdio>','int value(); int main(){std::printf("%d",value());return 0;}','') -join $nl)
Raw src/value.cpp (('#include "value.hpp"','int value(){return value_constant;}','') -join $nl)
Raw include/value.hpp (('#pragma once','inline constexpr int value_constant=17;','') -join $nl)
Configure build
$cmhash=ToolHash $CMake
function Selection($tree,$cfg){
 $inv="$tree/bf-dependencies/A/$cfg/inventory.txt"
 $raw=[string](& $Graph --observe-capture --workspace $root --inventory $inv --expect-inventory (Digest $inv));A ($LASTEXITCODE -eq 0) "capture $raw"
 $cp="state/$tree-$cfg-capture.json";Raw $cp $raw;$c=$raw|ConvertFrom-Json
 $idx=@(Get-ChildItem "$root/$tree/.cmake/api/v1/reply" -Filter 'index-*.json');A ($idx.Count -eq 1) 'index'
 $prefix="$tree/.cmake/api/v1/reply/";$ip=$prefix+$idx[0].Name;$i=Get-Content "$root/$ip" -Raw|ConvertFrom-Json
 $mp=$prefix+$i.reply.'codemodel-v2'.jsonFile;$m=Get-Content "$root/$mp" -Raw|ConvertFrom-Json;$t=($m.configurations|Where-Object name -eq $cfg).targets|Where-Object name -eq A;$tp=$prefix+$t.jsonFile
 $cl=$c.compilerPathDeclaration;$link=(Join-Path (Split-Path $cl) link.exe).Replace('\','/')
 $paths=@(Get-ChildItem "$root/$tree" -Recurse -File|Where-Object {$_.FullName.Replace('\','/') -like "*/$cfg/*" -and $_.Extension -in @('.exe','.obj','.pdb','.ilk','.lib','.dll') -and $_.FullName -notmatch 'CMakeFiles'}|ForEach-Object {$_.FullName.Substring($root.Length+1).Replace('\','/')}|Sort-Object)
 A ($paths.Count -ge 4 -and @($paths|Where-Object {$_ -like '*.pdb'}).Count -ge 1 -and @($paths|Where-Object {$_ -like '*.obj'}).Count -eq 2) "artifacts $paths"
 [ordered]@{format='build-artifact-selection-v1';workspace=$root.ToLowerInvariant();buildDirectory=$tree;capture=(Ref $cp);index=(Ref $ip);codemodel=(Ref $mp);targetReply=(Ref $tp);cmakePath=$CMake.Replace('\','/');cmakeBlake3=$cmhash;compilerBlake3=(ToolHash $cl);linkPath=$link;linkBlake3=(ToolHash $link);references=@((Ref CMakeLists.txt),(Ref "$tree/CMakeCache.txt"));artifacts=$paths;prior=$null}
}
function Audit($name,$m,$status,$mode='full',$code=0,$reason=''){
 $p="state/$name-selection.json";Save $p $m;$hash=Digest $p
 $sw=[Diagnostics.Stopwatch]::StartNew();$raw=[string](& $Graph --audit-build-artifacts --workspace $root --manifest $p --expect-manifest $hash --mode $mode);$rc=$LASTEXITCODE;$sw.Stop()
 Raw "state/$name-result.json" $raw;$r=$raw|ConvertFrom-Json
 A ($rc -eq $code) "$name exit=$rc expected=$code $raw"
 if($reason){A ($r.reason -eq $reason) "$name reason $($r.reason) expected $reason"}
 if(!$code){
  A ((!$status -or $r.status -eq $status) -and $r.freshEndpointChecks -eq 2 -and !$r.cacheReuseAuthorized -and !$r.completeToolchainVerified -and !$r.externalIncludesVerified -and !$r.buildExecutionAuthenticated -and !$r.priorAuthenticated -and !$r.workspaceChanged -and $r.requiresFullQualification) "status $name $raw"
  if($mode -eq 'full'){Raw "state/$name-observation.json" $r.observationContent;A ((Digest "state/$name-observation.json") -eq $r.observationBlake3) 'exact observation'}
  else{A ($null -eq $r.observationContent) 'summary'}
 }
 [pscustomobject]@{data=$r;wallMs=$sw.Elapsed.TotalMilliseconds;bytes=$enc.GetByteCount($raw)+1}
}
$results=@()
foreach($cfg in @('Release','Debug')){
 $cold=Build build $cfg "$cfg-cold";A ($cold.value -eq '17') 'cold semantics'
 $m=Selection build $cfg;$initial=Audit "$cfg-initial" $m observed
 $m.prior=Ref "state/$cfg-initial-observation.json"
 $warm=Build build $cfg "$cfg-warm";A ($warm.value -eq '17') 'warm semantics'
 $m=Selection build $cfg;$m.prior=Ref "state/$cfg-initial-observation.json"
 $match=Audit "$cfg-warm" $m selected_bytes_matched
 $compact=Audit "$cfg-summary" $m selected_bytes_matched summary
 A ($match.data.observationBlake3 -eq $compact.data.observationBlake3 -and $compact.bytes -lt $match.bytes) 'compact'
 $exe="build/$cfg/A.exe";$oldExe=[IO.File]::ReadAllBytes("$root/$exe")
 $pdb=@($m.artifacts|Where-Object {$_ -like '*.pdb'})[0];$oldPdb=[IO.File]::ReadAllBytes("$root/$pdb")
 try{[IO.File]::AppendAllText("$root/$pdb",'drift');$r=Audit "$cfg-pdb-drift" $m artifact_drift summary;A ($r.data.changedArtifacts.Count -eq 1 -and $r.data.changedArtifacts[0].after.path -eq $pdb) 'PDB drift'}finally{[IO.File]::WriteAllBytes("$root/$pdb",$oldPdb)}
 $beforeEnv=[Environment]::GetEnvironmentVariable('CL','Process')
 try{[Environment]::SetEnvironmentVariable('CL','/DWA21_AUDIT_ONLY=1','Process');$r=Audit "$cfg-env-drift" $m inputs_changed_outputs_matched summary;A (!$r.data.inputsMatched -and $r.data.artifactsMatched) 'environment drift'}finally{[Environment]::SetEnvironmentVariable('CL',$beforeEnv,'Process')}
 $original=[IO.File]::ReadAllBytes("$root/include/value.hpp")
 Raw include/value.hpp (('#pragma once','inline constexpr int value_constant=23;','') -join $nl)
 $r=Audit "$cfg-stale-capture" $m '' summary 2 artifact_capture_changed
 $stale=Selection build $cfg;$stale.prior=$m.prior;$r=Audit "$cfg-unbuilt-input" $stale inputs_changed_outputs_matched
 A ($r.data.artifactsMatched -and !$r.data.inputsMatched -and !$r.data.cacheReuseAuthorized) 'stale outputs not authorized'
 $incremental=Build build $cfg "$cfg-edited";$edit=$incremental;$recovered=$false
 if($incremental.value -ne '23'){
  A ($incremental.value -eq '17') 'unexpected edited semantics'
  Copy-Item "$root/$exe" "$root/state/$cfg-stale-after-build.exe"
  Copy-Item "$root/build/A.dir/$cfg/A.tlog/Microsoft.Build.CPPTasks.CL.read.1.tlog" "$root/state/$cfg-compiler-read.tlog"
  $s=Selection build $cfg;$s.prior=$m.prior
  $r=Audit "$cfg-after-stale-build" $s '' full
  A (!$r.data.inputsMatched -and !$r.data.cacheReuseAuthorized -and $r.data.status -in @('inputs_changed_outputs_matched','inputs_and_outputs_changed')) 'stale build audit'
  # Test-only, explicit recovery of a disposable build tree. Never automatically clean production.
  $edit=Build build $cfg "$cfg-recovery" $true;$recovered=$true
 }
 A ($edit.value -eq '23') 'edited semantics after explicit recovery'
 $m=Selection build $cfg;$m.prior=Ref "state/$cfg-initial-observation.json";$edited=Audit "$cfg-edited" $m inputs_and_outputs_changed
 $m.prior=Ref "state/$cfg-edited-observation.json"
 $newExe=[IO.File]::ReadAllBytes("$root/$exe")
 try{[IO.File]::WriteAllBytes("$root/$exe",$oldExe);$r=Audit "$cfg-stale-exe" $m artifact_drift;A ($r.data.changedArtifacts.Count -eq 1 -and $r.data.changedArtifacts[0].after.path -eq $exe -and [string](& "$root/$exe") -eq '17') 'stale executable replay'}finally{[IO.File]::WriteAllBytes("$root/$exe",$newExe)}
 $r=Audit "$cfg-restored" $m selected_bytes_matched summary
 $paths=$m.artifacts;$m.artifacts=@($paths|Where-Object {$_ -ne $exe});$r=Audit "$cfg-missing-target" $m '' summary 2 artifact_target_output_missing
 $m.artifacts=@($paths)+@($paths[0]);$r=Audit "$cfg-alias" $m '' summary 2 artifact_output_scope
 $m.artifacts=$paths;$hash=$m.linkBlake3;$m.linkBlake3='1'*64;$r=Audit "$cfg-link-drift" $m '' summary 2 transaction_image_digest;$m.linkBlake3=$hash
 Copy-Item "$root/$exe" "$root/state/$cfg-edited.exe"
 [IO.File]::WriteAllBytes("$root/include/value.hpp",$original)
 $results+=@([ordered]@{configuration=$cfg;coldMs=$cold.wallMs;warmMs=$warm.wallMs;incrementalEditedMs=$incremental.wallMs;incrementalValue=$incremental.value;rebuildRequired=$recovered;qualifiedEditedMs=$edit.wallMs;fullBytes=$match.bytes;compactBytes=$compact.bytes;artifacts=$paths.Count;refusals=4;driftCases=4;oldValue=17;newValue=23;initialObservation=$initial.data.observationBlake3;editedObservation=$edited.data.observationBlake3})
}
Configure isolated
$iso=Build isolated Release isolated-cold;A ($iso.value -eq '17') 'isolated semantics'
$m=Selection isolated Release;$r=Audit isolated $m observed;$m.prior=Ref state/Release-initial-observation.json;$r=Audit isolated-cross-tree $m '' summary 2 artifact_prior_scope
Save state/analysis.json ([ordered]@{format='wa21a-fixture-v1';workspace=$root;results=$results;isolatedMs=$iso.wallMs;isolatedValue=17;crossTreeRefusal=$true;cacheReuseAuthorized=$false})
Get-ChildItem "$root/state" -File|Copy-Item -Destination $Evidence
"WA21a artifact integrity passed"
