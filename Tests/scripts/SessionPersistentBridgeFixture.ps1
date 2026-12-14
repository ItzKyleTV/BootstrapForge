param([string]$Graph,[string]$Cli,[string]$Root,[string]$CMake,[string]$IndexPath,[string]$IndexHash)
$ErrorActionPreference='Stop';$enc=[Text.UTF8Encoding]::new($false);$adapter=Join-Path (Split-Path $Cli) BootstrapForgeInspectionAdapter.exe
function Assert($c,$m){if(!$c){throw $m}}
function Raw($p,$s){[IO.File]::WriteAllText("$Root/$p",[string]$s,$enc)}
function Save($p,$v){Raw $p ($v|ConvertTo-Json -Depth 30 -Compress)}
function Digest($p){$r=& $Cli stat --workspace $Root --path $p --hash --json|ConvertFrom-Json;Assert ($LASTEXITCODE -eq 0 -and $r.file.blake3) "hash $p";$r.file.blake3}
function Ref($p){[ordered]@{path=$p;blake3=(Digest $p)}}
function Options($path,$digest){@('--path','src','--max-results','256','--index-baseline',$path,'--expect-persistent-index',$digest)}
function Request($options){[ordered]@{selection=[ordered]@{operation='index';options=$options};readBytes=2097152;outputBytes=131072}}
function Batch($name,$requests,$expected=0){
    $p="state/bridge-$name-request.json";Save $p ([ordered]@{schemaVersion=1;requests=$requests})
    $sw=[Diagnostics.Stopwatch]::StartNew()
    $proc=Start-Process $adapter -ArgumentList @('--workspace',('"' + $Root + '"')) -RedirectStandardInput "$Root/$p" -RedirectStandardOutput "$Root/state/bridge-$name-result.json" -RedirectStandardError "$Root/state/bridge-$name-error.txt" -PassThru -NoNewWindow
    $null=$proc.Handle;Assert ($proc.WaitForExit(25000)) 'adapter timeout';$sw.Stop()
    $r=Get-Content "$Root/state/bridge-$name-result.json" -Raw|ConvertFrom-Json
    Assert ($proc.ExitCode -eq $expected) "adapter $name exit=$($proc.ExitCode) expected=$expected $($r|ConvertTo-Json -Depth 5 -Compress)"
    [pscustomobject]@{data=$r;wallMs=$sw.Elapsed.TotalMilliseconds;bytes=(Get-Item "$Root/state/bridge-$name-result.json").Length}
}
function CheckRows($r,$persist,$local,$fresh,$digest,$config){
    Assert ($r.exitCode -eq 0 -and !$r.workspaceChanged -and !$r.approvalRequired -and $r.indexBaselineStatus -eq 'persistent_untrusted' -and $r.persistentIndexBlake3 -eq $digest -and $r.persistentIndexContext.configuration -eq $config -and !$r.persistentCandidatesAuthenticated -and !$r.persistentCoverageVerified -and $r.inspection.persistentReusedSymbolScans -eq $persist -and $r.inspection.sessionReusedSymbolScans -eq $local -and $r.inspection.freshSymbolScans -eq $fresh -and $r.inspection.freshContentVerificationRequired -and $r.inspection.complete) "row counts expected $persist/$local/$fresh actual $($r.inspection|ConvertTo-Json -Compress)"
}
function Rows($r){$v=@(foreach($row in $r.indexFiles){[ordered]@{path=$row.path;blake3=$row.blake3;sizeBytes=$row.sizeBytes;symbols=$row.symbols}});$v|ConvertTo-Json -Depth 20 -Compress}
$original=Get-Content "$Root/$IndexPath" -Raw|ConvertFrom-Json
Assert ((Digest $IndexPath) -eq $IndexHash -and $original.context.configuration -eq 'Release') 'initial index identity'
$opts=Options $IndexPath $IndexHash
$first=Batch initial @((Request $opts),(Request $opts))
foreach($x in $first.data.responses){CheckRows $x.result 2 0 0 $IndexHash Release;Assert (@($x.result.indexFiles|Where-Object symbolOrigin -eq 'persistent_untrusted').Count -eq 2) 'origin'}
$restart=Batch restart @((Request $opts))
CheckRows $restart.data.responses[0].result 2 0 0 $IndexHash Release
$fresh=Batch fresh @((Request @('--path','src','--max-results','256','--fresh-index')))
Assert ((Rows $first.data.responses[0].result) -ceq (Rows $fresh.data.responses[0].result) -and (Rows $restart.data.responses[0].result) -ceq (Rows $fresh.data.responses[0].result)) 'exact fresh/restarted row equality'
# Actual second configuration capture. Same source bytes, distinct context.
& $CMake --build "$Root/build" --config Debug --parallel 2 *> "$Root/state/bridge-debug-build.log"
Assert ($LASTEXITCODE -eq 0) 'Debug fixture build'
$inv='build/bf-dependencies/A/Debug/inventory.txt';$raw=[string](& $Graph --observe-capture --workspace $Root --inventory $inv --expect-inventory (Digest $inv))
Assert ($LASTEXITCODE -eq 0) 'Debug capture';Raw state/bridge-debug-capture.json $raw
Save state/bridge-debug-selection.json ([ordered]@{format='persistent-source-index-selection-v1';workspace=$Root.Replace('\','/').ToLowerInvariant();capture=(Ref state/bridge-debug-capture.json);prior=$null;strategy='fresh';names=@('main','other');changedPaths=@()})
$raw=[string](& $Graph --prepare-source-index --workspace $Root --manifest state/bridge-debug-selection.json --expect-manifest (Digest state/bridge-debug-selection.json) --mode full)
Assert ($LASTEXITCODE -eq 0) 'Debug index';Raw state/bridge-debug-index-result.json $raw;$dr=$raw|ConvertFrom-Json;Raw state/bridge-debug-index.json $dr.indexContent;$dh=Digest state/bridge-debug-index.json
Assert ($dh -eq $dr.indexBlake3 -and $dh -ne $IndexHash) 'distinct context'
$dopts=Options state/bridge-debug-index.json $dh
# Change a source outside the capture; never reuse its old row. Session-only
# fresh scans stay isolated by exact selected index digest.
$before=[IO.File]::ReadAllBytes("$Root/src/b.cpp")
try{
    Raw src/b.cpp ('int bridge_new(){return 17;}'+[char]10)
    $mixed=Batch contexts @((Request $opts),(Request $opts),(Request $dopts),(Request $dopts),(Request $opts))
    $v=$mixed.data.responses
    CheckRows $v[0].result 1 0 1 $IndexHash Release
    CheckRows $v[1].result 1 1 0 $IndexHash Release
    CheckRows $v[2].result 1 0 1 $dh Debug
    CheckRows $v[3].result 1 1 0 $dh Debug
    CheckRows $v[4].result 1 1 0 $IndexHash Release
    foreach($x in $v){$row=$x.result.indexFiles|Where-Object path -eq 'src/b.cpp';Assert ($row.symbols.name -contains 'bridge_new' -and $row.symbols.name -notcontains 'other') 'changed row'}
    $cold=Batch changed-restart @((Request $opts))
    CheckRows $cold.data.responses[0].result 1 0 1 $IndexHash Release
}finally{[IO.File]::WriteAllBytes("$Root/src/b.cpp",$before)}
# Rehashed forged anchor: native source verification rescans; never trusted.
$bad=Get-Content "$Root/$IndexPath" -Raw|ConvertFrom-Json
$row=$bad.files|Where-Object path -eq 'src/a.cpp';$row.symbols[0].byteOffset=0
Save state/bridge-forged.json $bad;$fh=Digest state/bridge-forged.json
$forged=Batch forged @((Request (Options state/bridge-forged.json $fh)),(Request (Options state/bridge-forged.json $fh)))
CheckRows $forged.data.responses[0].result 1 0 1 $fh Release
CheckRows $forged.data.responses[1].result 1 1 0 $fh Release
Assert ((Rows $forged.data.responses[0].result) -ceq (Rows $fresh.data.responses[0].result)) 'forged location fallback exact'
# Invalid selected digest, scanner and context refuse instead of silent fresh.
$r=Batch wrong-digest @((Request (Options $IndexPath ('1'*64)))) 8
Assert ($r.data.responses[0].result.exitCode -ne 0) 'wrong digest'
$bad=Get-Content "$Root/$IndexPath" -Raw|ConvertFrom-Json;$bad.scanner='old-scanner';Save state/bridge-old-scanner.json $bad
$r=Batch scanner @((Request (Options state/bridge-old-scanner.json (Digest state/bridge-old-scanner.json)))) 8
Assert ($r.data.responses[0].result.exitCode -ne 0) 'scanner'
$project=$original.context.project;$before=[IO.File]::ReadAllBytes("$Root/$project")
try{Raw $project ([IO.File]::ReadAllText("$Root/$project")+' ');$r=Batch project-drift @((Request $opts)) 8;Assert ($r.data.responses[0].result.exitCode -ne 0) 'context drift'}finally{[IO.File]::WriteAllBytes("$Root/$project",$before)}
$r=Batch unpinned @((Request @('--path','src','--index-baseline',$IndexPath))) 2
Assert ($r.data.received -eq 0) 'unpinned client refusal'
Assert ((Digest $IndexPath) -eq $IndexHash) 'source unchanged'
Save state/bridge-analysis.json ([ordered]@{format='wa19a-bridge-fixture-v1';contexts=2;initialImported=2;restartImported=2;freshMissCached=$true;crossContextMissIsolated=$true;changedRestartFresh=$true;forgedAnchorRescanned=$true;refusals=4;freshRowsMatched=$true;releaseIndex=$IndexHash;debugIndex=$dh;freshWallMs=$fresh.wallMs;restartWallMs=$restart.wallMs;freshBytes=$fresh.bytes;restartBytes=$restart.bytes;callerRowsAuthenticated=$false})
'WA19a actual compiler-index session bridge, two configurations, restart and invalidation passed'
