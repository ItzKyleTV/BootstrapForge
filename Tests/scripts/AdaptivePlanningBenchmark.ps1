# ABA-07b: paired original guarded and combined guarded planning on new disposable local fixtures.
[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$Repository,
    [Parameter(Mandatory=$true)][string]$OutputDirectory,
    [Parameter(Mandatory=$true)][string]$CMake,
    [ValidateSet('Release','Debug')][string]$Configuration='Release',
    [ValidateRange(3,9)][int]$Pairs=5
)
$ErrorActionPreference='Stop'
if($Pairs%2 -ne 1){throw 'Odd pair count required'}
$repo=[IO.Path]::GetFullPath($Repository);$out=[IO.Path]::GetFullPath($OutputDirectory)
if(Test-Path -LiteralPath $out){throw 'Output directory already exists'}
if(!$out.StartsWith(($repo.TrimEnd('\')+'\out\'),[StringComparison]::OrdinalIgnoreCase)){throw 'Output must be under repository out'}
$bin=Join-Path $repo ("out/build/vs2022-"+$Configuration.ToLower()+"/bin/"+$Configuration)
$graph=Join-Path $bin 'BootstrapForgeDependencyGraph.exe';$cli=Join-Path $bin 'BootstrapForgeCLI.exe'
$ctest=Join-Path (Split-Path $CMake) 'ctest.exe'
$capture=(Join-Path $repo 'cmake/CompilerDependencyCapture.cmake').Replace('\','/')
$runner=$PSCommandPath
foreach($p in @($graph,$cli,$CMake,$ctest,$capture,$runner)){if(!(Test-Path -LiteralPath $p -PathType Leaf)){throw "Missing input $p"}}
New-Item -ItemType Directory -Path $out|Out-Null
$w=Join-Path $out 'fixture'
foreach($p in @('src','include','state','build/.cmake/api/v1/query')){New-Item -ItemType Directory -Path (Join-Path $w $p) -Force|Out-Null}
$utf=[Text.UTF8Encoding]::new($false)
function WriteBytes([string]$Path,[string]$Value){[IO.File]::WriteAllText($Path,$Value,$utf)}
function WriteJson([string]$Path,$Value){WriteBytes $Path ($Value|ConvertTo-Json -Depth 40 -Compress)}
function Save([string]$Name,$Value){WriteJson (Join-Path $w $Name) $Value}
function Raw([string]$Name,[string]$Value){WriteBytes (Join-Path $w $Name) $Value}
$script:measured=$false
$script:requests=[Collections.Generic.List[object]]::new()
function InvokeNative([string]$Role,[string]$Exe,[string[]]$Arguments,[int]$Expected=0){
    $sw=[Diagnostics.Stopwatch]::StartNew()
    $old=$ErrorActionPreference;$ErrorActionPreference='Continue'
    try{$lines=@(& $Exe @Arguments 2>&1);$rc=$LASTEXITCODE}
    finally{$ErrorActionPreference=$old}
    $sw.Stop()
    # PowerShell line transport, not original raw bytes. Native receipts retain raw hex.
    $raw=($lines|ForEach-Object {[string]$_}) -join [Environment]::NewLine
    if($raw.Length -gt 1048576){throw "Output bound $Role"}
    if($script:measured){$script:requests.Add([ordered]@{role=$Role;image=$Exe;arguments=$Arguments;exitCode=$rc;wallMilliseconds=$sw.Elapsed.TotalMilliseconds;normalizedOutput=$raw})}
    if($rc -ne $Expected){throw "Unexpected exit $Role expected=$Expected actual=$rc : $raw"}
    return $raw
}
function G([string]$Role,[string[]]$Arguments,[int]$Expected=0){InvokeNative $Role $graph $Arguments $Expected}
function Digest([string]$Root,[string]$Path){
    $j=InvokeNative 'hash' $cli @('stat','--workspace',$Root,'--path',$Path,'--hash','--json')|ConvertFrom-Json
    if($j.status -ne 'success' -or $j.file.blake3 -notmatch '^[0-9a-f]{64}$'){throw "Invalid hash $Path"}
    $j.file.blake3
}
function Ref([string]$Path){[ordered]@{path=$Path;blake3=(Digest $w $Path)}}
function ImageRef([string]$Path){[ordered]@{path=$Path;blake3=(Digest (Split-Path $Path) (Split-Path $Path -Leaf))}}
function Check($Condition,[string]$Reason){if(!$Condition){throw $Reason}}
$nl=[Environment]::NewLine
$source0='#include "provider.hpp"'+$nl+'#include <cstdio>'+$nl+'int main(){std::puts("baseline");return value()==17?0:1;}'+$nl
$source1='#include "provider.hpp"'+$nl+'#include <cstdio>'+$nl+'int main(){std::puts("edited");return value()!=17;}'+$nl
$sourceTestFail='#include "provider.hpp"'+$nl+'int main(){return value()==18?0:1;}'+$nl
$sourceBuildFail='int main(){return missing_provider();}'+$nl
Raw 'CMakeLists.txt' @"
cmake_minimum_required(VERSION 3.28)
project(AdaptiveBenchmarkFixture LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
include("$capture")
add_executable(A src/a.cpp)
target_include_directories(A PRIVATE include)
bootstrapforge_capture_dependencies(A)
add_executable(B src/b.cpp)
enable_testing()
add_test(NAME ATest COMMAND A)
add_test(NAME BTest COMMAND B)
"@
Raw 'src/a.cpp' $source0
Raw 'src/b.cpp' ('int main(){return 0;}'+$nl)
Raw 'include/provider.hpp' ('#pragma once'+$nl+'inline int value(){return 17;}'+$nl)
Raw 'build/.cmake/api/v1/query/codemodel-v2' ''
Save 'state/scope.json' ([ordered]@{format='workspace-change-scope-v1';roots=@(@{path='.';recursive=$false},@{path='src';recursive=$true},@{path='include';recursive=$true});exclusions=@()})
$bp=Join-Path $w 'build'
$buildArgs=@('--build',$bp,'--config',$Configuration,'--parallel','2')
$testArgs=@('--test-dir',$bp,'-C',$Configuration,'--parallel','1','--no-tests=error','--output-on-failure')
$listArgs=@('--test-dir',$bp,'-C',$Configuration,'--show-only=json-v1')
[void](InvokeNative 'setup-configure' $CMake @('-S',$w,'-B',$bp,'-G','Visual Studio 17 2022','-A','x64'))
[void](InvokeNative 'setup-build' $CMake $buildArgs)
$inventory=InvokeNative 'setup-inventory' $ctest $listArgs
Raw 'state/tests.json' $inventory
$tests=$inventory|ConvertFrom-Json
Check ($tests.tests.Count -eq 2 -and ($tests.tests.name -join ',') -eq 'ATest,BTest') 'Unexpected tests'
$index=@(Get-ChildItem "$bp/.cmake/api/v1/reply/index-*.json")
Check ($index.Count -eq 1) 'Unique index required'
$idx='build/.cmake/api/v1/reply/'+$index[0].Name
$indexData=Get-Content -LiteralPath $index[0].FullName -Raw|ConvertFrom-Json
$model='build/.cmake/api/v1/reply/'+$indexData.reply.'codemodel-v2'.jsonFile
$scope=Ref 'state/scope.json'
$baseline=G 'setup-snapshot' @('--snapshot-changes','--workspace',$w,'--scope',$scope.path,'--expect-scope',$scope.blake3)
Raw 'state/baseline.json' $baseline
Save 'state/coordination.json' ([ordered]@{format='workspace-change-coordination-v1';scope=$scope;baseline=(Ref 'state/baseline.json');observations=@()})
$coord=Ref 'state/coordination.json'
$indexRef=Ref $idx;$modelRef=Ref $model;$testRef=Ref 'state/tests.json'
$rootRef=Ref 'CMakeLists.txt';$cacheRef=Ref 'build/CMakeCache.txt'
$cmImage=ImageRef $CMake;$ctImage=ImageRef $ctest
$compilerInventory="build/bf-dependencies/A/$Configuration/inventory.txt"
$decl=@(Get-Content -LiteralPath (Join-Path $w $compilerInventory))
Check ($decl.Count -ge 7 -and $decl[0] -eq 'bf-msvc-capture-inventory-v1' -and $decl[2] -eq $Configuration) 'Invalid compiler inventory'
$compilerImage=ImageRef $decl[3]
$provenance=[ordered]@{
    format='adaptive-automation-benchmark-provenance-v1';configuration=$Configuration
    runner=(ImageRef $runner);graph=(ImageRef $graph);cli=(ImageRef $cli);cmake=$cmImage;ctest=$ctImage
    capture=(ImageRef $capture);compiler=$compilerImage;compilerInventory=(Ref $compilerInventory);scope=$scope;baseline=(Ref 'state/baseline.json');coordination=$coord
    index=$indexRef;codemodel=$modelRef;testInventory=$testRef;rootCMake=$rootRef;cache=$cacheRef
    powershell=$PSVersionTable.PSVersion.ToString();os=[Environment]::OSVersion.VersionString;logicalProcessors=[Environment]::ProcessorCount
    fixture=$w;pairCount=$Pairs;ordering='alternate per pair, two excluded warmups per positive workload'
    measuredBoundary='after reset/build/test and input capture; includes native calls, manifest serialization, hashing and output transport; excludes independent post-arm oracle'
    manualControl='original guarded observation/plan/execution (legacy arm label)'
    automatedControl='combined advisory packet and separate unchanged execution (combined arm label); no-op same original poll'
    timing='Stopwatch wall; native internal stage times for automated execution; whole workflow descendant count unavailable'
}
WriteJson (Join-Path $out 'provenance.json') $provenance
function Snapshot(){G 'oracle-snapshot' @('--snapshot-changes','--workspace',$w,'--scope',$scope.path,'--expect-scope',$scope.blake3)|ConvertFrom-Json}
function ArtifactHashes(){@((Digest $w "build/$Configuration/A.exe"),(Digest $w "build/$Configuration/B.exe"))}
function VerifyPass([string]$Log){
    Check ($Log -match '100% tests passed, 0 tests failed out of 2') 'Pass summary missing'
    foreach($name in @('ATest','BTest')){Check ($Log -match ("(?m)^\s*[12]/2 Test #[12]: "+$name+"\s+\.*\s*Passed\s+")) "Pass row missing: $name"}
}
function Reset([string]$Scenario){
    Raw 'src/a.cpp' $source0
    [void](InvokeNative 'reset-build' $CMake $buildArgs)
    VerifyPass (InvokeNative 'reset-test' $ctest $testArgs)
    Check ((InvokeNative 'reset-marker' (Join-Path $bp "$Configuration/A.exe") @()) -eq 'baseline') 'Baseline runtime marker mismatch'
    $s=Snapshot
    Check (($s|ConvertTo-Json -Depth 20 -Compress) -eq (($baseline|ConvertFrom-Json)|ConvertTo-Json -Depth 20 -Compress)) 'Baseline reset mismatch'
    $pre=ArtifactHashes
    switch($Scenario){
        'noop' {}
        'edit' {Raw 'src/a.cpp' $source1}
        'buildfail' {Raw 'src/a.cpp' $sourceBuildFail}
        'testfail' {Raw 'src/a.cpp' $sourceTestFail}
        default{throw 'Unknown scenario'}
    }
    [ordered]@{snapshot=(Snapshot);preArtifacts=$pre}
}
function Auto([string]$Scenario,[string]$Prefix){
    $raw=G 'coordinate' @('--coordinate-changes','--workspace',$w,'--manifest',$coord.path,'--expect-manifest',$coord.blake3)
    $change=$raw|ConvertFrom-Json
    if($Scenario -eq 'noop'){
        Check ($change.status -eq 'no_net_change' -and $change.pending.Count -eq 0 -and !$change.baselineAdvanced) 'Invalid no-op disposition'
        return [ordered]@{outcome='qualified_unchanged';receipt=$change;internalStages=0;observedJobProcesses=0}
    }
    Check ($change.status -eq 'pending_review' -and $change.pending.Count -eq 1 -and $change.pending[0].path -eq 'src/a.cpp') 'Wrong pending path'
    Raw "state/$Prefix-changes.json" $raw
    $changeRef=Ref "state/$Prefix-changes.json"
    Save "state/$Prefix-request.json" ([ordered]@{format='coordinated-build-request-v1';configuration=$Configuration;coordination=$coord;changeReport=$changeRef;dependency=$null;managed=@();references=@()})
    $request=Ref "state/$Prefix-request.json"
    $raw=G 'plan' @('--plan-coordinated-build','--workspace',$w,'--manifest',$request.path,'--expect-manifest',$request.blake3)
    $plan=$raw|ConvertFrom-Json
    Check ($plan.status -eq 'full_build_review') 'Unexpected review'
    Raw "state/$Prefix-plan.json" $raw
    $planRef=Ref "state/$Prefix-plan.json"
    Save "state/$Prefix-execution.json" ([ordered]@{format='coordinated-build-execution-v2';mode='default_build_all_tests';request=$request;reviewedPlan=$planRef;buildDirectory='build';index=$indexRef;codemodel=$modelRef;testInventory=$testRef;cmakePath=$cmImage.path.Replace('\','/');cmakeBlake3=$cmImage.blake3;ctestPath=$ctImage.path.Replace('\','/');ctestBlake3=$ctImage.blake3;references=@($rootRef,$cacheRef);timeoutMilliseconds=30000;parallel=2})
    $exec=Ref "state/$Prefix-execution.json"
    $expected=if($Scenario -eq 'edit'){0}else{8}
    # Explicit fixture-only execution authorization, not an approval mechanism.
    $raw=G 'execute' @('--execute-coordinated-build','--workspace',$w,'--manifest',$exec.path,'--expect-manifest',$exec.blake3,'--authorize-execution',$exec.blake3) $expected
    $r=$raw|ConvertFrom-Json
    Raw "state/$Prefix-result.json" $raw
    Check (!$r.baselineAdvanced) 'Unexpected promotion'
    if($Scenario -eq 'edit'){
        Check ($r.status -eq 'default_build_and_tests_passed' -and $r.completionEvidenceReady -and $r.ordinaryPassRowsVerified -and $r.stages.Count -eq 5 -and $r.testArtifacts.Count -eq 2) 'Incomplete automated qualification'
        $outcome='passed'
    }else{
        $stage=if($Scenario -eq 'buildfail'){'default_build'}else{'all_registered_tests'}
        Check ($r.status -eq 'execution_failed' -and $r.failedStage -eq $stage -and !$r.completionEvidenceReady) 'Incorrect automated failure'
        $outcome=$stage
    }
    $processes=($r.stages|ForEach-Object {$_.execution.jobProcessCount}|Measure-Object -Sum).Sum
    [ordered]@{outcome=$outcome;receipt=$r;internalStages=$r.stages.Count;observedJobProcesses=$processes}
}
function Combined([string]$Scenario,[string]$Prefix){
    # Keep the already efficient no-change observation path unchanged.
    if($Scenario -eq 'noop'){return (Auto $Scenario $Prefix)}
    $prepPath="state/$Prefix-prepare.json"
    $paths=[ordered]@{changeReport="state/$Prefix-changes.json";request="state/$Prefix-request.json";reviewedPlan="state/$Prefix-plan.json";execution="state/$Prefix-execution.json"}
    $context=[ordered]@{buildDirectory='build';index=$indexRef;codemodel=$modelRef;testInventory=$testRef;cmakePath=$cmImage.path.Replace('\','/');cmakeBlake3=$cmImage.blake3;ctestPath=$ctImage.path.Replace('\','/');ctestBlake3=$ctImage.blake3;references=@($rootRef,$cacheRef);timeoutMilliseconds=30000;parallel=2}
    Save $prepPath ([ordered]@{format='coordinated-build-prepare-v1';configuration=$Configuration;coordination=$coord;dependency=$null;managed=@();references=@();execution=$context;outputs=$paths})
    $prep=Ref $prepPath
    $raw=G 'prepare' @('--prepare-coordinated-build','--workspace',$w,'--manifest',$prep.path,'--expect-manifest',$prep.blake3)
    $packet=$raw|ConvertFrom-Json
    Check ($packet.status -eq 'full_build_review' -and $packet.artifacts.Count -eq 4 -and !$packet.publicationPerformed -and !$packet.executionAuthority -and $packet.requiresSeparateExecutionAuthorization) 'Invalid packet'
    Raw "state/$Prefix-packet.json" $raw
    $roles=@('changeReport','request','reviewedPlan','execution')
    for($i=0;$i -lt 4;$i++){
        $a=$packet.artifacts[$i];$role=$roles[$i]
        Check ($a.role -eq $role -and $a.reference.path -eq $paths[$role] -and $a.reference.blake3 -match '^[0-9a-f]{64}$') 'Unexpected packet artifact'
        $bytes=$utf.GetBytes([string]$a.bytes)
        $stream=[IO.File]::Open((Join-Path $w $paths[$role]),[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
        try{$stream.Write($bytes,0,$bytes.Length);$stream.Flush($true)}finally{$stream.Dispose()}
    }
    $exec=$packet.execution
    Check ($exec.path -eq $paths.execution -and $exec.blake3 -eq $packet.artifacts[3].reference.blake3) 'Packet execution reference mismatch'
    $expected=if($Scenario -eq 'edit'){0}else{8}
    $raw=G 'execute' @('--execute-coordinated-build','--workspace',$w,'--manifest',$exec.path,'--expect-manifest',$exec.blake3,'--authorize-execution',$exec.blake3) $expected
    $r=$raw|ConvertFrom-Json
    Raw "state/$Prefix-result.json" $raw
    Check (!$r.baselineAdvanced) 'Unexpected promotion'
    if($Scenario -eq 'edit'){
        Check ($r.status -eq 'default_build_and_tests_passed' -and $r.completionEvidenceReady -and $r.ordinaryPassRowsVerified -and $r.stages.Count -eq 5 -and $r.testArtifacts.Count -eq 2) 'Incomplete combined qualification'
        $outcome='passed'
    }else{
        $stage=if($Scenario -eq 'buildfail'){'default_build'}else{'all_registered_tests'}
        Check ($r.status -eq 'execution_failed' -and $r.failedStage -eq $stage -and !$r.completionEvidenceReady) 'Incorrect combined failure'
        $outcome=$stage
    }
    $processes=($r.stages|ForEach-Object {$_.execution.jobProcessCount}|Measure-Object -Sum).Sum
    [ordered]@{outcome=$outcome;receipt=$r;internalStages=$r.stages.Count;observedJobProcesses=$processes;packet=$packet}
}
function Arm([string]$Scenario,[string]$Mode,[string]$Prefix,[bool]$Warmup,[int]$Pair,[int]$Order){
    $before=Reset $Scenario
    $script:requests.Clear();$script:measured=$true
    $sw=[Diagnostics.Stopwatch]::StartNew()
    try{$result=if($Mode -eq 'legacy'){Auto $Scenario $Prefix}else{Combined $Scenario $Prefix}}
    finally{$sw.Stop();$script:measured=$false}
    $after=Snapshot
    Check (($before.snapshot|ConvertTo-Json -Depth 20 -Compress) -eq ($after|ConvertTo-Json -Depth 20 -Compress)) 'Watched input drift'
    $artifactHashes=ArtifactHashes
    if($Scenario -eq 'noop'){Check (($before.preArtifacts -join ',') -eq ($artifactHashes -join ',')) 'No-op artifacts changed'}
    $runtimeMarker=$null
    if($Scenario -in @('noop','edit')){
        VerifyPass (InvokeNative 'oracle-test' $ctest $testArgs)
        $runtimeMarker=InvokeNative 'oracle-marker' (Join-Path $bp "$Configuration/A.exe") @()
        $expectedMarker=if($Scenario -eq 'edit'){'edited'}else{'baseline'}
        Check ($runtimeMarker -eq $expectedMarker) 'Runtime marker mismatch (stale or wrong binary)'
        if($Scenario -eq 'edit'){Check ($before.preArtifacts[0] -ne $artifactHashes[0]) 'Edited executable identity unchanged'}
    }
    if($Scenario -eq 'edit'){
        $seen=@($result.receipt.testArtifacts|Sort-Object path|ForEach-Object {$_.blake3})
        Check (($seen -join ',') -eq ($artifactHashes -join ',')) 'Native artifact fingerprint mismatch'
    }
    if($Scenario -eq 'buildfail'){
        Check ($result.receipt.stages[-1].execution.diagnosticTail -match 'error C3861' -and $result.receipt.stages[-1].execution.diagnosticTail -match 'missing_provider') 'Wrong automated build failure'
    }
    if($Scenario -eq 'testfail'){
        Check ($result.receipt.stages[-1].execution.diagnosticTail -match 'ATest.*Failed') 'Wrong automated test failure'
    }
    if($Mode -eq 'combined' -and $Scenario -ne 'noop'){
        foreach($a in $result.packet.artifacts){Check ((Digest $w $a.reference.path) -eq $a.reference.blake3) 'Packet transport digest mismatch'}
        $request=$result.packet.artifacts[1].reference
        $legacyPlan=G 'oracle-legacy-plan' @('--plan-coordinated-build','--workspace',$w,'--manifest',$request.path,'--expect-manifest',$request.blake3)
        Check ($legacyPlan -eq $result.packet.artifacts[2].bytes) 'Legacy plan byte mismatch'
    }
    $row=[ordered]@{scenario=$Scenario;arm=$Mode;pair=$Pair;order=$Order;warmup=$Warmup;outcome=$result.outcome;wallMilliseconds=$sw.Elapsed.TotalMilliseconds;topLevelLaunches=$script:requests.Count;executionStages=$result.internalStages;observedJobProcesses=$result.observedJobProcesses;artifactBlake3=$artifactHashes;inputFiles=$before.snapshot.files;sourceUnchanged=$true;runtimeMarker=$runtimeMarker;requests=@($script:requests.ToArray());receipt=$result.receipt}
    WriteJson (Join-Path $out "$Prefix.json") $row
    Write-Host "$Prefix $($row.outcome) $([math]::Round($row.wallMilliseconds,2)) ms launches=$($row.topLevelLaunches)"
    return $row
}
$rows=[Collections.Generic.List[object]]::new()
foreach($scenario in @('noop','edit','buildfail','testfail')){
    $count=if($scenario -in @('noop','edit')){$Pairs}else{1}
    for($i=0;$i -le $count;$i++){
        if($i -eq 0 -and $scenario -in @('buildfail','testfail')){continue}
        $modes=if($i%2 -eq 0){@('combined','legacy')}else{@('legacy','combined')}
        $pairRows=@()
        for($k=0;$k -lt 2;$k++){
            $mode=$modes[$k]
            $row=Arm $scenario $mode "$scenario-$i-$mode" ($i -eq 0) $i ($k+1)
            $rows.Add($row);$pairRows+=,$row
        }
        Check ($pairRows[0].outcome -eq $pairRows[1].outcome) 'Paired outcome mismatch'
        Check (($pairRows[0].inputFiles|ConvertTo-Json -Depth 20 -Compress) -eq ($pairRows[1].inputFiles|ConvertTo-Json -Depth 20 -Compress)) 'Paired inputs differ'
    }
}
# Attempt a stale reviewed plan after resetting the source.
[void](Reset 'noop')
$stale=Ref 'state/edit-1-combined-execution.json'
$script:requests.Clear();$script:measured=$true
try{$raw=G 'stale-execution' @('--execute-coordinated-build','--workspace',$w,'--manifest',$stale.path,'--expect-manifest',$stale.blake3,'--authorize-execution',$stale.blake3) 2}
finally{$script:measured=$false}
$refused=$raw|ConvertFrom-Json
Check ($refused.status -eq 'refused' -and $refused.reason -eq 'build_coordination_changes_stale') 'Stale review not refused'
WriteJson (Join-Path $out 'stale-refusal.json') ([ordered]@{receipt=$refused;requests=@($script:requests.ToArray())})
foreach($pair in @(@($provenance.graph,$graph),@($provenance.cli,$cli),@($provenance.cmake,$CMake),@($provenance.ctest,$ctest),@($provenance.capture,$capture),@($provenance.compiler,$compilerImage.path),@($provenance.runner,$runner))){
    Check ((ImageRef $pair[1]).blake3 -eq $pair[0].blake3) 'Tool identity drift'
}
function Median($Values){$sorted=@($Values|Sort-Object);$sorted[[int][math]::Floor($sorted.Count/2)]}
$summary=@(foreach($scenario in @('noop','edit','buildfail','testfail')){
    $manual=@($rows|Where-Object {$_.scenario -eq $scenario -and $_.arm -eq 'legacy' -and !$_.warmup})
    $auto=@($rows|Where-Object {$_.scenario -eq $scenario -and $_.arm -eq 'combined' -and !$_.warmup})
    $mm=Median @($manual.wallMilliseconds);$am=Median @($auto.wallMilliseconds)
    [ordered]@{scenario=$scenario;pairs=$manual.Count;legacyMedianMs=$mm;combinedMedianMs=$am;ratio=$am/$mm;legacyLaunches=@($manual.topLevelLaunches);combinedLaunches=@($auto.topLevelLaunches);combinedInternalStages=@($auto.executionStages);combinedObservedJobProcesses=@($auto.observedJobProcesses);allOutcomesMatched=$true}
})
$report=[ordered]@{format='adaptive-planning-benchmark-v1';status='qualified_observation';configuration=$Configuration;provenance=$provenance;summary=$summary;measuredArms=@($rows|Where-Object {!$_.warmup}).Count;warmupArms=@($rows|Where-Object {$_.warmup}).Count;staleRefusal=$refused.reason;legacyAndCombinedUseSameExecutor=$true;wholeWorkflowDescendantCountsAvailable=$false;humanTimeMeasured=$false;resourceComparisonAvailable=$false;limitations=@('Synthetic small fixture, same machine, sequential execution; no general speedup or human productivity claim','No-op uses identical original observation path; no claimed optimization','Both arms use exact same v2 executor; combined packet checked against legacy planner outside measurement','Top-level native calls include CLI hashes; both arms retain native stage job counts, not whole workflow totals','Independent oracle (tests, runtime marker, and binary hashes) and setup/reset excluded from timed boundary; no CPU/memory measurement','Failure cases are one pair each, not statistical estimates')}
WriteJson (Join-Path $out 'report.json') $report
$report.summary|ConvertTo-Json -Depth 8
