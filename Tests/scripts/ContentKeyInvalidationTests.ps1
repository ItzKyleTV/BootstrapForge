param([string]$CMake,[string]$Cli,[string]$Helper,[string]$Evidence)
$ErrorActionPreference='Stop';$nl=[char]10;$enc=[Text.UTF8Encoding]::new($false)
$root=(Join-Path $env:LOCALAPPDATA ('bf-content-key-'+[Guid]::NewGuid().ToString('N'))).Replace('\','/')
$Evidence=Join-Path $Evidence ([Guid]::NewGuid().ToString('N'));New-Item -ItemType Directory "$root/src","$root/include",$Evidence|Out-Null
"content key fixture=$root evidence=$Evidence"
function A($c,$m){if(!$c){throw $m}}
function Raw($p,$s){[IO.File]::WriteAllText("$root/$p",[string]$s,$enc)}
function Save($p,$v){[IO.File]::WriteAllText("$Evidence/$p",($v|ConvertTo-Json -Depth 25 -Compress),$enc)}
function Digest($p){$x=& $Cli stat --workspace $root --path $p --hash --json|ConvertFrom-Json;A ($LASTEXITCODE -eq 0 -and $x.file.blake3) "hash $p";$x.file.blake3}
function Run($name,$exe,$arguments,$success=$true){
 $sw=[Diagnostics.Stopwatch]::StartNew();$ErrorActionPreference='Continue'
 & $exe @arguments *> "$Evidence/$name.log";$rc=$LASTEXITCODE;$sw.Stop();$ErrorActionPreference='Stop'
 A ($(if($success){$rc -eq 0}else{$rc -ne 0})) "$name exit $rc"
 $sw.Elapsed.TotalMilliseconds
}
$cm=@'
cmake_minimum_required(VERSION 3.28)
project(ContentKeyFixture LANGUAGES CXX)
enable_testing()
add_executable(A src/main.cpp src/value.cpp src/other.cpp)
target_include_directories(A PRIVATE include)
target_compile_features(A PRIVATE cxx_std_23)
target_compile_options(A PRIVATE /Zi)
target_link_options(A PRIVATE /DEBUG /INCREMENTAL:NO)
include("HELPER_PATH")
bootstrapforge_content_key(A src/value.cpp include/value.hpp include/detail.hpp)
bootstrapforge_content_key(A src/other.cpp include/other.hpp)
add_test(NAME ATest COMMAND A)
'@
$cm=$cm.Replace('HELPER_PATH',$Helper.Replace('\','/'));Raw CMakeLists.txt $cm
Raw src/main.cpp (('#include <cstdio>','int value(); int other(); int main(){std::printf("%d,%d",value(),other());return 0;}','') -join $nl)
Raw src/value.cpp (('#include "value.hpp"','int value(){return detail_value;}','') -join $nl)
Raw src/other.cpp (('#include "other.hpp"','int other(){return other_value;}','') -join $nl)
Raw include/value.hpp (('#pragma once','#include "detail.hpp"','') -join $nl)
Raw include/other.hpp (('#pragma once','inline constexpr int other_value=9;','') -join $nl)
function Header($v){Raw include/detail.hpp (('#pragma once',"inline constexpr int detail_value=$v;",'') -join $nl)}
Header 17
function Configure($tree,$label){Run "$label-configure" $CMake @('-S',$root,'-B',"$root/$tree",'-G','Visual Studio 17 2022','-A','x64')}
function Build($tree,$cfg,$label,$value){
 $ms=Run "$label-build" $CMake @('--build',"$root/$tree",'--config',$cfg,'--target','A','--parallel','2')
 $exe="$root/$tree/$cfg/A.exe";$out=[string](& $exe);A ($LASTEXITCODE -eq 0 -and $out -eq "$value,9") "$label semantic result $out"
 $null=Run "$label-test" (Join-Path (Split-Path $CMake) ctest.exe) @('--test-dir',"$root/$tree",'-C',$cfg,'--output-on-failure')
 $obj=[ordered]@{};foreach($p in @('main','value','other')){$obj[$p]=Digest "$tree/A.dir/$cfg/$p.obj"}
 $pdb=[ordered]@{compile=(Digest "$tree/A.dir/$cfg/vc143.pdb");link=(Digest "$tree/$cfg/A.pdb")}
 [ordered]@{wallMs=$ms;output=$out;objects=$obj;pdb=$pdb;exe=(Digest "$tree/$cfg/A.exe")}
}
$initMs=Configure build initial;$initial=@{}
foreach($cfg in @('Release','Debug')){$initial[$cfg]=Build build $cfg "$cfg-initial" 17}
$warmMs=Configure build warm
foreach($cfg in @('Release','Debug')){$x=Build build $cfg "$cfg-warm" 17;foreach($p in @('main','value','other')){A ($x.objects[$p] -eq $initial[$cfg].objects[$p]) 'warm identity'}}
# Same length and original timestamp: only content changes.
$stamp=(Get-Item "$root/include/detail.hpp").LastWriteTimeUtc;$size=(Get-Item "$root/include/detail.hpp").Length
$old=@{};foreach($cfg in @('Release','Debug')){$old[$cfg]=$initial[$cfg]}
$results=@()
for($i=0;$i -lt 3;$i++){
 $value=@(23,31,17)[$i];Header $value;[IO.File]::SetLastWriteTimeUtc("$root/include/detail.hpp",$stamp)
 A ((Get-Item "$root/include/detail.hpp").Length -eq $size -and (Get-Item "$root/include/detail.hpp").LastWriteTimeUtc -eq $stamp) 'same length and time'
 $tree="fresh-$i";$arms=@{};$order=if($i%2 -eq 0){@('incremental','fresh')}else{@('fresh','incremental')}
 foreach($arm in $order){
  $b=if($arm -eq 'incremental'){'build'}else{$tree};$ms=Configure $b "$i-$arm";$rows=@{}
  foreach($cfg in @('Release','Debug')){$rows[$cfg]=Build $b $cfg "$i-$arm-$cfg" $value}
  $arms[$arm]=[ordered]@{configureMs=$ms;configs=$rows}
 }
 foreach($cfg in @('Release','Debug')){
  $x=$arms.incremental.configs[$cfg];$y=$arms.fresh.configs[$cfg]
  A ($x.objects.main -eq $old[$cfg].objects.main -and $x.objects.other -eq $old[$cfg].objects.other -and $x.objects.value -ne $old[$cfg].objects.value -and $x.output -eq $y.output) 'selective rebuild'
  $old[$cfg]=$x
 }
 $results+=@([ordered]@{pair=$i;first=$order[0];value=$value;sameTimestamp=$true;incremental=$arms.incremental;fresh=$arms.fresh})
}
# Native configure refusals, isolated output paths; preserve original source.
$bad=@(
 @('duplicate','bootstrapforge_content_key(A src/value.cpp include/detail.hpp)'),
 @('nonmember','bootstrapforge_content_key(A src/missing.cpp include/detail.hpp)'),
 @('badpath','bootstrapforge_content_key(A src/main.cpp ../outside.hpp)'),
 @('missing','bootstrapforge_content_key(A src/main.cpp include/missing.hpp)'),
 @('duplicate-input','bootstrapforge_content_key(A src/main.cpp include/detail.hpp include/detail.hpp)'),
 @('multiple-targets',('add_library(B STATIC src/other.cpp)'+$nl+'bootstrapforge_content_key(A src/main.cpp include/detail.hpp)'))
)
foreach($case in $bad){$name=$case[0];Raw CMakeLists.txt ($cm+$nl+$case[1]);$null=Run "refusal-$name" $CMake @('-S',$root,'-B',"$root/refusal-$name",'-G','Visual Studio 17 2022','-A','x64') $false;A ((Get-Content "$Evidence/refusal-$name.log" -Raw) -match 'Content-key|content-key|content key') "refusal $name diagnosis"}
Raw CMakeLists.txt $cm
Save analysis.json ([ordered]@{format='wa21b-content-key-fixture-v1';workspace=$root;initialConfigureMs=$initMs;warmConfigureMs=$warmMs;initial=$initial;pairs=$results;refusals=6;cacheReuseAuthorized=$false;explicitConfigureRequired=$true})
Copy-Item "$root/CMakeLists.txt" "$Evidence/CMakeLists.txt"
'WA21b content key fixture passed'
