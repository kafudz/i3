#!perl
# vim:ts=4:sw=4:expandtab
# Runs i3bar against a fake i3 to check that failed or malformed command and
# subscription replies are reported, and that an absurd frame size is rejected.
use i3test;
use IO::Socket::UNIX;
use Socket qw(SOCK_STREAM);
use File::Temp qw(tempdir);
use POSIX qw(:sys_wait_h);

my $dir = tempdir(CLEANUP => 1);

sub run_i3bar {
    return run_i3bar_with(0, @_);
}

sub run_i3bar_stalled {
    return run_i3bar_with(1, @_);
}

# With $terminate set, the connection stays open and i3bar gets SIGTERM.
sub run_i3bar_with {
    my ($terminate, @frames) = @_;
    my $path = "$dir/sock";
    unlink $path;
    my $server = IO::Socket::UNIX->new(Local => $path, Listen => 1, Type => SOCK_STREAM)
        or die "listen: $!";
    local $SIG{CHLD} = 'DEFAULT';
    my $pid = fork // die "fork: $!";
    if ($pid == 0) {
        open(STDOUT, '>', "$dir/log");
        open(STDERR, '>&', \*STDOUT);
        exec('i3bar', '--bar_id=bar-0', "--socket=$path") or POSIX::_exit(127);
    }
    local $SIG{ALRM} = sub { die "i3bar never connected\n" };
    alarm 10;
    my $conn = $server->accept;
    alarm 0;
    # Wait for the first request, so that i3bar is fully set up.
    $conn->sysread(my $request, 4096);
    $conn->syswrite($_) for @frames;
    if ($terminate) {
        select(undef, undef, undef, 0.5);
        kill 'TERM', $pid;
    } else {
        $conn->shutdown(1);
    }

    my $status;
    for (1 .. 100) {
        if (waitpid($pid, WNOHANG) == $pid) {
            $status = $?;
            last;
        }
        select(undef, undef, undef, 0.1);
    }
    kill 'KILL', $pid unless defined $status;
    open(my $fh, '<', "$dir/log") or die "log: $!";
    my $log = do { local $/; <$fh> };
    return ($status, $log);
}

sub frame {
    my ($type, $payload) = @_;
    return 'i3-ipc' . pack('LL', length($payload), $type) . $payload;
}

my ($status, $log) = run_i3bar(
    frame(0, '[{"success":true},{"success":false,"error":"no such thing"}]'),
    frame(2, '{"success":false}'),
    frame(0, '[{"succ'),
    frame(2, 'null'),
);
is($status, 0, 'i3bar survives bad replies and exits on EOF');
like($log, qr/Command failed: no such thing/, 'failed command is reported');
like($log, qr/Subscribing to events failed/, 'failed subscription is reported');
like($log, qr/Malformed command reply/, 'truncated command reply is reported');
like($log, qr/Malformed subscribe reply/, 'non-object subscribe reply is reported');

($status, $log) = run_i3bar('i3-ipc' . pack('LL', 0xFFFFFFFF, 0));
ok(defined $status && WIFEXITED($status) && WEXITSTATUS($status) == 1,
   'absurd frame size is a clean failure');
like($log, qr/exceeds the limit/, 'and is reported');

# A reply which arrives byte by byte is reassembled.
($status, $log) = run_i3bar(split(//, frame(2, '{"success":false}')));
like($log, qr/Subscribing to events failed/, 'fragmented reply is reassembled');

# A stalled message must not block the event loop: i3bar still handles signals.
($status, $log) = run_i3bar_stalled('i3-ip');
ok(defined $status, 'i3bar reacts to SIGTERM while a message is incomplete');

($status, $log) = run_i3bar(substr(frame(2, '{"success":true}'), 0, -3));
ok(defined $status && WIFEXITED($status) && WEXITSTATUS($status) == 1,
   'EOF in the middle of a message is a failure');
like($log, qr/in the middle of a message/, 'and is reported');

done_testing;
