#!perl
# vim:ts=4:sw=4:expandtab
# Malformed workspace replies and mode events must leave i3bar running with its
# previous workspaces, which a click on the first button reveals.
use i3test;
use i3test::XTEST;
use IO::Socket::UNIX;
use Socket qw(SOCK_STREAM);
use File::Temp qw(tempdir);

local $SIG{PIPE} = 'IGNORE';
my $dir = tempdir(CLEANUP => 1);
my $server = IO::Socket::UNIX->new(Local => "$dir/sock", Listen => 1, Type => SOCK_STREAM)
    or die "listen: $!";

my $pid = fork // die "fork: $!";
if ($pid == 0) {
    open(STDOUT, '>', "$dir/log");
    open(STDERR, '>&', \*STDOUT);
    exec('i3bar', '--bar_id=bar-0', "--socket=$dir/sock") or POSIX::_exit(127);
}
my $conn = $server->accept;

# Returns everything i3bar has sent.
sub drain {
    my $data = '';
    while (1) {
        vec(my $bits = '', fileno($conn), 1) = 1;
        last unless select($bits, undef, undef, 0.2);
        last unless $conn->sysread($data, 65536, length($data));
    }
    return $data;
}

sub push_frame {
    my ($type, $payload) = @_;
    $conn->syswrite('i3-ipc' . pack('LL', length($payload), $type) . $payload);
    select(undef, undef, undef, 0.3);
    drain();
}

my ($WORKSPACES, $OUTPUTS, $BAR_CONFIG, $MODE) = (1, 3, 6, 0x80000002);

sub workspace {
    my ($extra) = @_;
    return qq({"num":-1,"name":"keep-me","output":"fake-0","visible":true,"focused":true$extra});
}

sub clicked_command {
    drain();
    xtest_button_press(1, 3, 3);
    xtest_button_release(1, 3, 3);
    # i3 grabs the buttons and has to pass the click on to i3bar.
    xtest_sync_with_i3;
    return drain();
}

push_frame($BAR_CONFIG, '{"id":"bar-0","mode":"dock","position":"top","bar_height":30}');
push_frame($OUTPUTS, '[{"name":"fake-0","active":true,"primary":false,'
    . '"rect":{"x":0,"y":0,"width":1024,"height":768},"current_workspace":"keep-me"}]');
push_frame($WORKSPACES, '[' . workspace('') . ']');
like(clicked_command(), qr/keep-me/, 'workspace button is shown');

for my $bad (
    '[' . workspace(''),                       # truncated
    '[true]', '{}', '[{"output":"fake-0"}]',   # not an object, no name
    '[{"name":7,"output":"fake-0"}]',
    '[' . workspace(',"output":"fake-0"') . ']',    # duplicate key
    '[' . workspace(',"id":1.5') . ']',
    '[' . workspace(',"rect":[1]') . ']',
    '[' x 100000,                                   # deeply nested
    '[{"name":"' . ('n' x 100000) . '","output":"fake-0"}]',
) {
    push_frame($WORKSPACES, $bad);
    like(clicked_command(), qr/keep-me/, 'workspaces kept after: ' . substr($bad, 0, 60));
}

for my $bad ('[true]', '{"change":', '{"change":5}', 'null', '{"change":"x","pango_markup":"y"}') {
    push_frame($MODE, $bad);
    like(clicked_command(), qr/keep-me/, "i3bar survives mode event: $bad");
}

kill 'TERM', $pid;
waitpid($pid, 0);

done_testing;
