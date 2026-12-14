param([Parameter(Mandatory=$true)][string]$Graph,[Parameter(Mandatory=$true)][string]$Cli,[Parameter(Mandatory=$true)][string]$Benchmark,[Parameter(Mandatory=$true)][string]$Base,[Parameter(Mandatory=$true)][string]$Alternate)
$ErrorActionPreference='Stop'
$root=Join-Path $env:TEMP ('bf-observation-'+[Guid]::NewGuid().ToString('N'))
$enc=[Text.UTF8Encoding]::new($false)
New-Item -ItemType Directory "$root/state","$root/out/agent-observations"|Out-Null
"fixture=$($root.Replace('\','/'))"
function Assert($c,$m){if(!$c){throw $m}}
function WriteText($p,$value){[IO.File]::WriteAllText((Join-Path $root $p),[string]$value,$enc)}
function Save($p,$v){WriteText $p ($v|ConvertTo-Json -Depth 40 -Compress)}
function Digest($r,$p){$v=& $Cli stat --workspace $r --path $p --hash --json|ConvertFrom-Json;Assert ($LASTEXITCODE -eq 0 -and $v.file.blake3) "hash $p";$v.file.blake3}
function Ref($p){[ordered]@{path=$p;blake3=(Digest $root $p)}}
function Image($p){[ordered]@{path=$p.Replace('\','/');blake3=(Digest (Split-Path $p) (Split-Path $p -Leaf))}}
function Stage($id,$op,$selectedInput,$expected,$da=$null,$na=$null){[ordered]@{id=$id;operation=$op;input=$selectedInput;expectedStatus=$expected;resultMode='full';authorizeDispatch=$da;authorizeNative=$na}}
$workspace=$root.Replace('\','/').ToLowerInvariant()
function Task($name,$stages){$p="state/task-$name.json";Save $p ([ordered]@{format='agent-task-run-v1';workspace=$workspace;task=$name;stages=@($stages)});Ref $p}
function Selection($name,$task){
    $run=[Guid]::NewGuid().ToString('N')+[Guid]::NewGuid().ToString('N')
    $p="state/observe-$name.json";Save $p ([ordered]@{format='agent-task-observation-v1';workspace=$workspace;task=$task;runId=$run;authorizeTask=$task.blake3})
    [pscustomobject]@{name=$name;path=$p;hash=(Digest $root $p);run=$run;log="out/agent-observations/$run.jsonl"}
}
function Observe($s,$cursor='start',$wait=0,$mode='summary',$expected=0,$label=''){
    $sw=[Diagnostics.Stopwatch]::StartNew()
    $raw=[string](& $Graph --observe-agent-task --workspace $root --manifest $s.path --expect-manifest $s.hash --cursor $cursor --wait-ms $wait --mode $mode)
    $rc=$LASTEXITCODE;$sw.Stop()
    $o=$raw|ConvertFrom-Json;Assert ($rc -eq $expected) "observe $($s.name)/$label expected $expected got $rc $raw"
    if($label){WriteText "state/$($s.name)-$label.json" $raw}
    [pscustomobject]@{data=$o;bytes=$enc.GetByteCount($raw);milliseconds=$sw.Elapsed.TotalMilliseconds}
}
function Execute($s,$expected,$auth=$null){
    if(!$auth){$auth=$s.hash}
    $raw=[string](& $Graph --run-observed-agent-task --workspace $root --manifest $s.path --expect-manifest $s.hash --authorize-observation $auth)
    $rc=$LASTEXITCODE;Assert ($rc -eq $expected) "execute $($s.name) expected $expected got $rc $raw"
    WriteText "state/$($s.name)-execute-$expected.json" $raw
    $raw|ConvertFrom-Json
}
function ExecuteBenchmarkSmoke($s){
    $raw=[string](& $Graph --run-observed-agent-task --workspace $root --manifest $s.path --expect-manifest $s.hash --authorize-observation $s.hash)
    $rc=$LASTEXITCODE
    Assert ($rc -eq 0 -or $rc -eq 8) "benchmark smoke $($s.name) returned non-benchmark exit $rc $raw"
    WriteText "state/$($s.name)-execute-$rc.json" $raw
    $result=$raw|ConvertFrom-Json
    $status=if($rc -eq 0){'completed'}else{'stopped'}
    Assert ($result.exitCode -eq $rc -and $result.status -eq $status) "benchmark smoke $($s.name) task outcome mismatch"
    $result
}
WriteText state/source.txt 'stable source'
$source=Ref state/source.txt
$verify=Stage inspect verify_reference $source matched
$short=Selection short (Task short @($verify))
$initial=Observe $short start 0 summary 0 before
Assert ($initial.data.status -eq 'not_started' -and $initial.data.records.Count -eq 0 -and $initial.data.nextCursor -eq 'start') 'not started'
$wrong='1'*64
$r=Execute $short 2 $wrong;Assert ($r.reason -eq 'observation_authorization' -and !(Test-Path "$root/$($short.log)")) 'wrong authorization'
$r=Execute $short 0
Assert ($r.status -eq 'completed') 'short success'
$o=Observe $short start 0 summary 0 terminal-summary
Assert ($o.data.status -eq 'terminal_observed' -and $o.data.records.Count -eq 5 -and $null -eq $o.data.receiptBytes -and $o.data.terminal.status -eq 'completed') 'short terminal'
$f=Observe $short $o.data.nextCursor 0 full 0 terminal-full
Assert ($f.data.records.Count -eq 0 -and $f.data.receiptBytes -ceq [IO.File]::ReadAllText("$root/state/short-execute-0.json")) 'exact receipt transport'
WriteText state/short-terminal.json $f.data.receiptBytes
Assert ((Digest $root state/short-terminal.json) -eq $f.data.terminal.receiptBlake3) 'short terminal hash'
$r=Execute $short 2;Assert ($r.reason -eq 'observation_create_new') 'reuse refused'
$r=Observe $short $wrong 0 summary 2 wrong-cursor;Assert ($r.data.reason -eq 'observation_cursor_unavailable') 'wrong cursor'
# Test incomplete and altered log observations using disposable files only.
$original=[IO.File]::ReadAllText("$root/$($short.log)")
$lines=$original.Split([char]10)
$cut=($lines[0..2] -join [char]10)+[char]10+$lines[3].Substring(0,30)
WriteText $short.log $cut
$r=Observe $short start 0 summary 0 torn
Assert ($r.data.status -eq 'incomplete' -and $r.data.trailingIncompleteRecord -and $r.data.records.Count -eq 3 -and $null -eq $r.data.terminal) 'torn tail'
$r=Observe $short $o.data.nextCursor 0 summary 2 truncated-cursor;Assert ($r.data.reason -eq 'observation_cursor_unavailable') 'truncated cursor'
WriteText $short.log ($original.Replace('"type":"opened"','"type":"forged"'))
$r=Observe $short start 0 summary 2 corrupt;Assert ($r.data.reason -eq 'observation_chain') 'corrupt record'
WriteText $short.log ($original+'x')
$r=Observe $short start 0 summary 2 terminal-tail;Assert ($r.data.reason -eq 'observation_terminal_tail') 'terminal tail'
WriteText $short.log $original
# Actual structured benchmark with deliberate slow fixture case, not a synthetic task sleep.
foreach($kind in @('workload','toolchain','input')){WriteText "state/$kind.txt" "fixture-$kind"}
$refs=@(foreach($kind in @('workload','toolchain','input')){[ordered]@{path="state/$kind.txt";blake3=(Digest $root "state/$kind.txt");role=$kind}})
$catalog=[ordered]@{format='project-benchmark-catalog-v1';configuration='Release';toolchain='fixture-msvc';references=$refs;argumentTemplate=@('structured-sweep-regression',@{parameter='size'},@{parameter='enabled'},@{parameter='text'});metrics=@{allocationBytes=@{kind='uint64';unit='bytes'};elapsedMs=@{kind='number';unit='ms'}};cases=@([ordered]@{id='slow';label='slow case';parameters=@{size=200;enabled=$true;text='typed arg'};expectedCorrectness='oracle';samples=13;timeoutMilliseconds=2000;regressionPercent=100})}
Save state/catalog.json $catalog
$cat=Ref state/catalog.json
$runner=Image $Benchmark;$baseImage=Image $Base;$alternateImage=Image $Alternate
# Use a deliberately slow fixture image on both sides so the task spans observation
# polls. Its measured timing classification is diagnostic only in this smoke test.
$exec=[ordered]@{format='agent-task-benchmark-execution-v1';catalog=$cat;runner=$runner;baseline=$alternateImage;candidate=$alternateImage;case='slow';timeoutMilliseconds=60000}
Save state/bench.json $exec;$br=Ref state/bench.json
$bench=Stage benchmark run_benchmark $br qualified $br.blake3 $cat.blake3
$long=Selection long (Task long @($verify,$bench))
# Launch actual foreground executable as an ordinary child of this test harness.
$args='--run-observed-agent-task --workspace "'+$root+'" --manifest '+$long.path+' --expect-manifest '+$long.hash+' --authorize-observation '+$long.hash
$proc=Start-Process -FilePath $Graph -ArgumentList $args -RedirectStandardOutput "$root/state/long-stdout.json" -RedirectStandardError "$root/state/long-stderr.txt" -PassThru -NoNewWindow
$null=$proc.Handle; $cursor='start';$seen=@();$incremental=0;$repeated=0;$polls=0;$pairedPolls=0;$physicalReadBytes=0;$incomplete=$false;$t0=[Diagnostics.Stopwatch]::StartNew()
try{
    do{
        Assert ($t0.Elapsed.TotalSeconds -lt 35) 'live observation deadline'
        $polls++
        $p=Observe $long $cursor 2000 summary 0 "poll-$polls"
        $physicalReadBytes+=$p.data.totalLogBytesRead
        $all=Observe $long start 0 summary
        if($p.data.totalRecords -eq $all.data.totalRecords){$incremental+=$p.bytes;$repeated+=$all.bytes;$pairedPolls++}
        foreach($event in $p.data.records){Assert ($event.sequence -eq $seen.Count) 'incremental order or duplicate';$seen+=@($event)}
        $cursor=$p.data.nextCursor
        if($p.data.status -eq 'incomplete' -and !$proc.HasExited){$incomplete=$true}
    }while($p.data.status -ne 'terminal_observed')
    $waited=$proc.WaitForExit(10000)
    Assert ($waited -and ($proc.ExitCode -eq 0 -or $proc.ExitCode -eq 8)) 'native task process exit'
}catch{if(!$proc.HasExited){$proc.Kill();$proc.WaitForExit()};throw}
Assert ($incomplete -and $seen.Count -gt 9 -and $polls -ge 2 -and
    ($p.data.terminal.status -eq 'completed' -or $p.data.terminal.status -eq 'stopped')) 'live multi-stage observation'
$full=Observe $long $cursor 0 full 0 terminal-full
$stdout=[IO.File]::ReadAllText("$root/state/long-stdout.json").TrimEnd([char]10)
Assert ($full.data.receiptBytes -ceq $stdout -and $full.data.records.Count -eq 0) 'live exact terminal'
WriteText state/long-terminal.json $full.data.receiptBytes
Assert ((Digest $root state/long-terminal.json) -eq $full.data.terminal.receiptBlake3) 'long terminal hash'
$report=$full.data.receiptBytes|ConvertFrom-Json
$native=$report.stageReceipts[1].receiptBytes|ConvertFrom-Json
Assert ($report.exitCode -eq $proc.ExitCode -and
    (($proc.ExitCode -eq 0 -and $report.status -eq 'completed' -and $full.data.terminal.status -eq 'completed') -or
     ($proc.ExitCode -eq 8 -and $report.status -eq 'stopped' -and $full.data.terminal.status -eq 'stopped'))) 'live task status receipt binding'
function VerifyProcess($name,$selection,$expectedExit,$nativeEnvelope){
    $o=Observe $selection start 0 output 0 process-output
    Assert ($o.data.processCount -eq 1 -and $o.data.finishedProcesses -eq 1 -and $null -eq $o.data.activeProcess -and $null -eq $o.data.receiptBytes) 'native process count'
    $events=@($o.data.records|ForEach-Object {$_.event})
    $start=@($events|Where-Object type -eq process_started)[0]
    $finish=@($events|Where-Object type -eq process_finished)[0]
    Assert ($start.pid -gt 0 -and $start.creationFiletime -match '^[0-9]+$' -and $start.jobAssigned -and $start.image.blake3 -eq $runner.blake3 -and $finish.rootExitCode -eq $expectedExit -and $finish.jobQuiescent -and $finish.pipeCaptureComplete) 'native process identity/exit'
    $bytes=[Collections.Generic.List[byte]]::new()
    foreach($event in @($events|Where-Object type -eq process_output)){
        Assert ($event.offset -eq $bytes.Count -and $event.byteCount -le 2048) 'process output offset'
        $chunk=[byte[]]@(for($i=0;$i -lt $event.hex.Length;$i+=2){[Convert]::ToByte($event.hex.Substring($i,2),16)})
        [IO.File]::WriteAllBytes("$root/state/$name-chunk-$($event.offset).bin",$chunk)
        Assert ((Digest $root "state/$name-chunk-$($event.offset).bin") -eq $event.blake3) 'process chunk digest'
        $bytes.AddRange($chunk)
    }
    [IO.File]::WriteAllBytes("$root/state/$name-prefix.bin",$bytes.ToArray())
    Assert ($bytes.Count -eq $finish.prefixBytes -and (Digest $root "state/$name-prefix.bin") -eq $finish.prefixBlake3 -and $finish.observedLogBytes -eq $nativeEnvelope.nativeExecution.combinedLogBytes -and $finish.observedLogBlake3 -eq $nativeEnvelope.nativeExecution.combinedLogBlake3) 'prefix/native receipt binding'
    $actual=$enc.GetBytes([string]$nativeEnvelope.nativeReceiptBytes)
    Assert ($actual.Length -eq $finish.observedLogBytes -and [Convert]::ToBase64String($bytes.ToArray()) -ceq [Convert]::ToBase64String([byte[]]@($actual|Select-Object -First $bytes.Count))) 'exact prefix bytes'
    $summary=Observe $selection start 0 summary 0 process-summary
    Assert (@($summary.data.records|Where-Object {$_.event.type -eq 'process_output' -and $_.event.PSObject.Properties.Name -contains 'hex'}).Count -eq 0) 'summary leaked raw bytes'
    $next=Observe $selection $o.data.nextCursor 0 output 0 process-empty
    Assert ($next.data.records.Count -eq 0 -and $null -eq $next.data.receiptBytes) 'output cursor repeated bytes'
    return $finish
}
function AssertBenchmarkReceipt($native,$samples,$expectedBaseline,$expectedCandidate){
    $rc=[int]$native.nativeExecution.rootExitCode
    Assert ($rc -eq 0 -or $rc -eq 8) 'benchmark runner exit not a qualified/regression outcome'
    $expectedStatus=if($rc -eq 0){'qualified'}else{'regression_detected'}
    Assert ($native.nativeReportMatched -and $native.nativeExecution.jobQuiescent -and
        $native.nativeExecution.jobTerminatedProcesses -eq 0 -and $native.exitCode -eq $rc -and
        $native.status -eq $expectedStatus) 'benchmark native receipt is not internally bound'
    $report=$native.nativeReceiptBytes|ConvertFrom-Json
    Assert ($report.format -eq 'project-benchmark-structured-v1' -and $report.status -eq $expectedStatus -and
        $report.exitCode -eq $rc -and $report.baseline.blake3 -eq $expectedBaseline -and
        $report.candidate.blake3 -eq $expectedCandidate -and $report.workload.caseId -eq 'slow' -and
        $report.correctness.equivalent -eq $true -and $report.pairs.Count -eq $samples) 'structured benchmark report contract'
    foreach($pair in $report.pairs){
        Assert ($pair.baseline.exitCode -eq 0 -and $pair.candidate.exitCode -eq 0 -and
            $pair.baseline.stdoutBytes -gt 0 -and $pair.candidate.stdoutBytes -gt 0) 'benchmark sample process evidence'
    }
    return $report
}
$longBenchmark=AssertBenchmarkReceipt $native 13 $alternateImage.blake3 $alternateImage.blake3
$longFinish=VerifyProcess long $long $native.nativeExecution.rootExitCode $native
# Deterministic end-to-end regression decision using the existing alternate image,
# whose structured-sweep-regression case adds a controlled 100 ms candidate delay.
$catalog.cases[0].samples=3;$catalog.cases[0].regressionPercent=30
Save state/regression-catalog.json $catalog;$regCat=Ref state/regression-catalog.json
$exec.catalog=$regCat;$exec.baseline=$baseImage;$exec.candidate=$alternateImage
Save state/regression-bench.json $exec;$regBenchRef=Ref state/regression-bench.json
$regStage=Stage regression run_benchmark $regBenchRef qualified $regBenchRef.blake3 $regCat.blake3
$regression=Selection regression (Task regression @($verify,$regStage))
$regResult=Execute $regression 8
Assert ($regResult.status -eq 'stopped' -and $regResult.exitCode -eq 8 -and
    $regResult.stageReceipts[1].nativeStatus -eq 'regression_detected' -and
    $regResult.stageReceipts[1].nativeExitCode -eq 8) 'deterministic benchmark regression task outcome'
$regNative=$regResult.stageReceipts[1].receiptBytes|ConvertFrom-Json
$regReport=AssertBenchmarkReceipt $regNative 3 $baseImage.blake3 $alternateImage.blake3
Assert ($regReport.summary.regressionDetected -eq $true -and
    $regReport.summary.regressionThresholdPercent -eq 30 -and
    $regReport.summary.slowerPairs -eq 3 -and $regReport.summary.wallChangePercent -ge 30) 'controlled genuine regression detection'
$regFinish=VerifyProcess regression $regression 8 $regNative
# Actual benchmark failure, with terminal stopped result.
$catalog.cases[0].expectedCorrectness='wrong'
Save state/failing-catalog.json $catalog;$badCat=Ref state/failing-catalog.json
$exec.baseline=$baseImage;$exec.candidate=$baseImage
$exec.catalog=$badCat;Save state/failing-bench.json $exec;$badRef=Ref state/failing-bench.json
$badStage=Stage benchmark run_benchmark $badRef qualified $badRef.blake3 $badCat.blake3
$failed=Selection failure (Task failure @($verify,$badStage))
$r=Execute $failed 8;Assert ($r.status -eq 'stopped') 'actual benchmark failure'
$f=Observe $failed start 0 full 0 terminal
Assert ($f.data.terminal.status -eq 'stopped' -and $f.data.terminal.exitCode -eq 8 -and $f.data.receiptBytes -ceq [IO.File]::ReadAllText("$root/state/failure-execute-8.json")) 'failure terminal'
$failedReceipt=($f.data.receiptBytes|ConvertFrom-Json).stageReceipts[1].receiptBytes|ConvertFrom-Json
$failureFinish=VerifyProcess failure $failed 2 $failedReceipt
# Larger actual native report must preserve an exact bounded prefix, not claim all bytes streamed.
$catalog.cases[0].expectedCorrectness='oracle';$catalog.cases[0].samples=21
Save state/large-catalog.json $catalog;$largeCat=Ref state/large-catalog.json
$exec.baseline=$baseImage;$exec.candidate=$baseImage
$exec.catalog=$largeCat;$exec.timeoutMilliseconds=120000
Save state/large-bench.json $exec;$largeRef=Ref state/large-bench.json
$largeStage=Stage benchmark run_benchmark $largeRef qualified $largeRef.blake3 $largeCat.blake3
$large=Selection large (Task large @($verify,$largeStage))
$r=ExecuteBenchmarkSmoke $large
$largeNative=$r.stageReceipts[1].receiptBytes|ConvertFrom-Json
$largeReport=AssertBenchmarkReceipt $largeNative 21 $baseImage.blake3 $baseImage.blake3
$largeFinish=VerifyProcess large $large $largeNative.nativeExecution.rootExitCode $largeNative
Assert ($largeFinish.prefixTruncated -and $largeFinish.prefixBytes -eq 8192 -and $largeFinish.observedLogBytes -gt 8192) 'bounded output prefix'
# Preflight refusal after exclusive open cannot be treated as a terminal success.
$stale=Selection stale (Task stale @($verify))
WriteText state/source.txt 'drift'
$r=Execute $stale 2;Assert ($r.reason -eq 'coordination_reference_changed') 'stale task'
$f=Observe $stale start 0 summary 0 incomplete
Assert ($f.data.status -eq 'incomplete' -and $f.data.records.Count -eq 1 -and $null -eq $f.data.terminal) 'preflight incomplete'
WriteText state/source.txt 'stable source'
# Different run selection must not read an earlier record chain.
$other=Selection other (Task other @($verify))
WriteText $other.log $original
$r=Observe $other start 0 summary 2 wrong-run;Assert ($r.data.reason -eq 'observation_chain') 'run identity'
Save state/qualification.json ([ordered]@{format='wa09a-observation-fixture-v1';workspace=$workspace;shortCompleted=$true;longObservationPassed=$true;longTaskStatus=$report.status;longTaskExitCode=$report.exitCode;longBenchmarkStatus=$longBenchmark.status;nativeFailureRetained=$true;controlledRegressionDetected=$true;regressionWallChangePercent=$regReport.summary.wallChangePercent;liveIncompleteObserved=$incomplete;polls=$polls;pairedPolls=$pairedPolls;physicalReadBytes=$physicalReadBytes;incrementalSummaryBytes=$incremental;repeatedPrefixSummaryBytes=$repeated;terminalReceiptBytes=$full.data.terminal.receiptByteCount;observedRecords=$seen.Count;refusals=8;preflightIncomplete=$true;rawChildLogStreaming=$true;processIdentities=4;prefixTruncated=$largeFinish.prefixTruncated;largeOutputBytes=$largeFinish.observedLogBytes;largePrefixBytes=$largeFinish.prefixBytes;longOutputBytes=$longFinish.observedLogBytes;failureOutputBytes=$failureFinish.observedLogBytes;regressionOutputBytes=$regFinish.observedLogBytes;processLivenessVerified=$false;elapsedSpeedupMeasured=$false})
'WA09a live observation smoke, bound benchmark receipts, deterministic regression and refusal cases passed'
