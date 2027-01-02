#!perl
# vim:ts=4:sw=4:expandtab
# i3 must drop IPC clients it can no longer write to, and must not buffer
# without limit for clients which do not read.
use i3test;
use IO::Socket::UNIX;
use Socket qw(SOCK_STREAM);

local $SIG{PIPE} = 'IGNORE';

sub frame {
    my ($type, $payload) = @_;
    return 'i3-ipc' . pack('LL', length($payload), $type) . $payload;
}

sub readable {
    my ($sock, $timeout) = @_;
    vec(my $bits = '', fileno($sock), 1) = 1;
    return select($bits, undef, undef, $timeout) > 0;
}

sub subscriber {
    my $sock = IO::Socket::UNIX->new(Peer => get_socket_path(), Type => SOCK_STREAM)
        or die "connect: $!";
    $sock->syswrite(frame(2, '["tick"]'));
    # Subscribe reply followed by the initial tick event.
    select(undef, undef, undef, 0.3);
    $sock->sysread(my $buf, 4096);
    return $sock;
}

sub send_tick {
    my ($payload) = @_;
    my $sock = IO::Socket::UNIX->new(Peer => get_socket_path(), Type => SOCK_STREAM)
        or die "connect: $!";
    my $msg = frame(10, $payload);
    my $sent = 0;
    while ($sent < length($msg)) {
        $sent += $sock->syswrite($msg, length($msg) - $sent, $sent) // die "write: $!";
    }
    die 'no tick reply' unless readable($sock, 5);
    $sock->sysread(my $buf, 4096);
}

# A client which closed only its reading side: writes fail, but i3 never sees EOF.
my $deaf = subscriber();
$deaf->shutdown(0);
send_tick('x');
select(undef, undef, undef, 0.5);
ok(!defined($deaf->syswrite('i')), 'client with a failing socket is disconnected');

# A client which does not read at all.
my $lazy = subscriber();
send_tick('a' x (8 * 1024 * 1024)) for 1 .. 12;
my ($total, $eof) = (0, 0);
while (readable($lazy, 2)) {
    my $n = $lazy->sysread(my $buf, 1 << 20);
    if (!$n) {
        $eof = 1;
        last;
    }
    $total += $n;
}
ok($eof, 'client exceeding the output limit is disconnected');
cmp_ok($total, '<', 80 * 1024 * 1024, 'and buffered output was bounded');

does_i3_live;

done_testing;
