param([Parameter(Mandatory=$true)][string]$Graph,[Parameter(Mandatory=$true)][string]$Cli,[Parameter(Mandatory=$true)][string]$CMake,[Parameter(Mandatory=$true)][string]$Capture)
$ErrorActionPreference='Stop'
$root=Join-Path $env:TEMP ('bf-index-'+[Guid]::NewGuid().ToString('N'))
$enc=[Text.UTF8Encoding]::new($false);$workspace=$root.Replace('\','/').ToLowerInvariant()
New-Item -ItemType Directory "$root/src","$root/include","$root/state"|Out-Null
"fixture=$($root.Replace('\','/'))"
function Assert($c,$m){if(!$c){throw $m}}
function WriteText($p,$v){[IO.File]::WriteAllText("$root/$p",[string]$v,$enc)}
function Save($p,$v){WriteText $p ($v|ConvertTo-Json -Depth 30 -Compress)}
function Digest($p){$r=& $Cli stat --workspace $root --path $p --hash --json|ConvertFrom-Json;Assert ($LASTEXITCODE -eq 0 -and $r.file.blake3) "hash $p";$r.file.blake3}
function Ref($p){[ordered]@{path=$p;blake3=(Digest $p)}}
$cmakeText=@'
cmake_minimum_required(VERSION 3.28)
project(IndexFixture LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
include("CAPTURE_PATH")
add_executable(A src/a.cpp src/b.cpp)
target_include_directories(A PRIVATE include)
bootstrapforge_capture_dependencies(A)
add_library(B STATIC src/b.cpp)
target_include_directories(B PRIVATE include)
bootstrapforge_capture_dependencies(B)
'@
WriteText CMakeLists.txt ($cmakeText.Replace('CAPTURE_PATH',$Capture.Replace('\','/')))
$comment=('// retained lexical scan workload '+('x'*80)+[char]10)*600
for($i=0;$i -lt 12;$i++){
    WriteText "include/h$i.hpp" ("#pragma once"+[char]10+$comment+"inline int indexed_$i(){return $i;}"+[char]10)
}
$includes=(@(for($i=0;$i -lt 12;$i++){'#include "h'+$i+'.hpp"'}) -join [char]10)+[char]10
WriteText src/a.cpp ($includes+"int main(){return indexed_0();}"+[char]10)
WriteText src/b.cpp ("#include "+'"h0.hpp"'+[char]10+"int other(){return indexed_0();}"+[char]10)
function Build($name,$configure=$false){
    if($configure){& $CMake -S $root -B "$root/build" -G 'Visual Studio 17 2022' -A x64 *> "$root/state/configure.log";Assert ($LASTEXITCODE -eq 0) 'configure'}
    & $CMake --build "$root/build" --config Release --parallel 2 *> "$root/state/$name-build.log";Assert ($LASTEXITCODE -eq 0) "build $name"
}
Build initial $true
$inv='build/bf-dependencies/A/Release/inventory.txt'
function Observe($name){
    $h=Digest $inv;$raw=[string](& $Graph --observe-capture --workspace $root --inventory $inv --expect-inventory $h)
    Assert ($LASTEXITCODE -eq 0) "observe $name $raw";WriteText "state/$name-capture.json" $raw
    Ref "state/$name-capture.json"
}
function Index($name,$m,$mode='full',$code=0,$reason=''){
    $p="state/$name-selection.json";Save $p $m;$h=Digest $p
    $sw=[Diagnostics.Stopwatch]::StartNew()
    $raw=[string](& $Graph --prepare-source-index --workspace $root --manifest $p --expect-manifest $h --mode $mode)
    $rc=$LASTEXITCODE;$sw.Stop();WriteText "state/$name-result.json" $raw;$r=$raw|ConvertFrom-Json
    Assert ($rc -eq $code) "index $name rc=$rc expected=$code $raw"
    if($reason){Assert ($r.reason -eq $reason) "index $name reason=$($r.reason) expected=$reason"}
    if(!$code){
        Assert ($r.status -eq 'indexed' -and !$r.symbolResolution -and !$r.captureFreshnessVerified -and !$r.coverageVerified -and !$r.approvalAuthority -and !$r.workspaceChanged -and $r.requiresFullQualification) 'index scope'
        if($mode -eq 'full'){WriteText "state/$name-index.json" $r.indexContent;Assert ((Digest "state/$name-index.json") -eq $r.indexBlake3 -and $enc.GetByteCount($r.indexContent) -eq $r.indexBytes) 'index content'}else{Assert ($null -eq $r.indexContent) 'summary content'}
    }
    [pscustomobject]@{data=$r;bytes=$enc.GetByteCount($raw);wallMs=$sw.Elapsed.TotalMilliseconds}
}
function Same($a,$b){
    Assert ($a.data.indexBlake3 -eq $b.data.indexBlake3 -and $a.data.candidateCount -eq $b.data.candidateCount -and $a.data.hits.Count -eq $b.data.hits.Count) 'index identity'
    foreach($k in 0..($a.data.hits.Count-1)){Assert (($a.data.hits[$k].symbol|ConvertTo-Json -Compress) -ceq ($b.data.hits[$k].symbol|ConvertTo-Json -Compress) -and $a.data.hits[$k].path -eq $b.data.hits[$k].path) 'query identity'}
    Assert (($a.data.changedPaths|ConvertTo-Json -Depth 8 -Compress) -ceq ($b.data.changedPaths|ConvertTo-Json -Depth 8 -Compress)) 'dependency identity'
}
$cap=Observe initial
$m=[ordered]@{format='persistent-source-index-selection-v1';workspace=$workspace;capture=$cap;prior=$null;strategy='fresh';names=@('indexed_0','indexed_11','main','other');changedPaths=@('include/h0.hpp','include/h11.hpp','include/missing.hpp')}
$fresh=Index fresh $m
& "$PSScriptRoot/SessionPersistentBridgeFixture.ps1" -Graph $Graph -Cli $Cli -Root $root -CMake $CMake -IndexPath state/fresh-index.json -IndexHash $fresh.data.indexBlake3
& "$PSScriptRoot/ContextCatalogFixture.ps1" -Graph $Graph -Cli $Cli -Root $root -Phase initial
& "$PSScriptRoot/EvidenceReuseFixture.ps1" -Graph $Graph -Cli $Cli -Root $root -Operation source_index -InputPath state/fresh-selection.json -ExpectedArtifact $fresh.data.indexBlake3 -WatchedPath src/a.cpp
& "$PSScriptRoot/WorkflowProfileAdapterFixture.ps1" -Graph $Graph -Cli $Cli -Root $root -Operation source_index -InputPath state/fresh-selection.json -ExpectedArtifact $fresh.data.indexBlake3
Assert ($fresh.data.files -eq 14 -and $fresh.data.scannedFiles -eq 14 -and $fresh.data.reusedFiles -eq 0 -and $fresh.data.hits.Count -eq 4 -and $fresh.data.observedAffectedSources.Count -eq 2 -and $fresh.data.changedPaths[0].observedConsumers.Count -eq 2 -and $fresh.data.changedPaths[1].observedConsumers.Count -eq 1 -and $fresh.data.changedPaths[2].observedConsumers.Count -eq 0) 'fresh query/graph'
$prior=Ref state/fresh-index.json;$m.prior=$prior;$m.strategy='reuse'
$reuse=Index reuse $m
Same $fresh $reuse
Assert ($reuse.data.reusedFiles -eq 14 -and $reuse.data.scannedFiles -eq 0 -and !$reuse.data.allSelectedRowsFreshlyScanned -and !$reuse.data.reusedCandidatesAuthenticated) 'persistent reuse'
$m.strategy='audit';$audit=Index audit $m;Same $fresh $audit
Assert ($audit.data.auditedFiles -eq 14 -and $audit.data.scannedFiles -eq 14 -and $audit.data.allSelectedRowsFreshlyScanned) 'independent audit'
$m.strategy='reuse'
$pairs=@()
for($i=0;$i -lt 5;$i++){
    if($i%2 -eq 0){$m.strategy='fresh';$m.prior=$null;$a=Index "pair-$i-fresh" $m summary;$m.strategy='reuse';$m.prior=$prior;$b=Index "pair-$i-reuse" $m summary}
    else{$b=Index "pair-$i-reuse" $m summary;$m.strategy='fresh';$m.prior=$null;$a=Index "pair-$i-fresh" $m summary;$m.strategy='reuse';$m.prior=$prior}
    Same $a $b
    $pairs+=@([ordered]@{pair=$i;freshWallMs=$a.wallMs;reuseWallMs=$b.wallMs;freshScanMs=$a.data.lexicalScanMilliseconds;reuseScanMs=$b.data.lexicalScanMilliseconds;freshScanBytes=$a.data.lexicallyScannedBytes;reuseScanBytes=$b.data.lexicallyScannedBytes;freshResponseBytes=$a.bytes;reuseResponseBytes=$b.bytes})
}
# Actual changed header followed by native MSVC rebuild: stale capture refuses,
# refreshed capture rescans just the changed row and matches full rebuild.
WriteText include/h0.hpp ("#pragma once"+[char]10+$comment+"inline int indexed_0(){return 0;}"+[char]10+"inline int new_symbol(){return 9;}"+[char]10)
$r=Index stale-capture $m summary 2 persistent_index_capture_changed
Build edited
$m.capture=Observe edited;$m.names=@('indexed_0','new_symbol','main','other')
$delta=Index delta $m
& "$PSScriptRoot/ContextCatalogFixture.ps1" -Graph $Graph -Cli $Cli -Root $root -Phase changed
Assert ($delta.data.reusedFiles -eq 13 -and $delta.data.scannedFiles -eq 1 -and $delta.data.hits.Count -eq 4) 'exact single-file invalidation'
$m.prior=$null;$m.strategy='fresh';$rebuilt=Index rebuilt $m;Same $delta $rebuilt
$m.prior=Ref state/delta-index.json;$m.strategy='audit';$r=Index delta-audit $m;Same $delta $r
Assert ($r.data.auditedFiles -eq 14) 'delta independent audit'
# Explicitly rehashed forged cached candidates are not trusted as complete.
# Remove a real row candidate; reuse is advisory; audit must reject omission.
$bad=$delta.data.indexContent|ConvertFrom-Json
$bad.files[0].symbols=@()
Save state/omitted-index.json $bad
$m.prior=Ref state/omitted-index.json
$r=Index omitted-audit $m summary 2 persistent_index_audit_mismatch
# Same source digest with false byte location is refused on reuse.
$bad=$delta.data.indexContent|ConvertFrom-Json
$bad.files[0].symbols[0].byteOffset=0
Save state/forged-index.json $bad
$m.prior=Ref state/forged-index.json;$m.strategy='reuse'
$r=Index forged-location $m summary 2 persistent_index_symbol_anchor
$m.prior=Ref state/delta-index.json
$m.names=@('main','main');$r=Index duplicate-name $m summary 2 persistent_index_query_name
$m.names=@('main')
# Project context changes invalidate every row even with identical source bytes.
$project='build/A.vcxproj';$projectOriginal=[IO.File]::ReadAllBytes("$root/$project");$projectBytes=[IO.File]::ReadAllText("$root/$project")
WriteText $project ($projectBytes+' ')
$r=Index stale-project $m summary 2 persistent_index_capture_changed
$m.capture=Observe changed-project
$r=Index context-change $m
Assert (!$r.data.contextMatched -and $r.data.scannedFiles -eq 14 -and $r.data.reusedFiles -eq 0) 'context invalidation'
# Scanner implementation identity is mandatory; a version drift never silently reuses.
$bad=$delta.data.indexContent|ConvertFrom-Json
$bad.scanner='cpp-lexical-candidates-v0'
Save state/old-scanner-index.json $bad
$m.prior=Ref state/old-scanner-index.json
$r=Index scanner-drift $m summary 2 persistent_index_prior_binding
$m.prior=Ref state/delta-index.json
# Restore exact project file, then actually remove one include from a unit.
[IO.File]::WriteAllBytes("$root/$project",$projectOriginal)
WriteText src/a.cpp (($includes -replace '#include "h11.hpp"\n','')+"int main(){return indexed_0();}"+[char]10)
Build removed
$m.capture=Observe removed;$m.names=@('indexed_11','main','other');$m.changedPaths=@('include/h11.hpp','include/h0.hpp')
$removed=Index removed $m
Assert ($removed.data.files -eq 13 -and $removed.data.reusedFiles -eq 12 -and $removed.data.scannedFiles -eq 1 -and $removed.data.changedPaths[1].observedConsumers.Count -eq 0 -and $removed.data.hits.Count -eq 2) 'removed dependency/symbol invalidation'
$m.prior=$null;$m.strategy='fresh';$removedFresh=Index removed-fresh $m;Same $removed $removedFresh
# No claim that synthetic project-byte edit is a successful compile.
Save state/qualification.json ([ordered]@{format='wa11a-index-fixture-v1';files=14;initialReused=14;deltaReused=13;deltaScanned=1;initialScannedBytes=$fresh.data.lexicallyScannedBytes;deltaScannedBytes=$delta.data.lexicallyScannedBytes;freshIndex=$fresh.data.indexBlake3;deltaIndex=$delta.data.indexBlake3;refusals=6;contextInvalidated=$true;removedFileInvalidated=$true;actualBuilds=3;pairs=$pairs})
'WA11a persistent index actual MSVC captures, exact reuse, delta and fresh audit passed'
