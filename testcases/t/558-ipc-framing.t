#!perl
# vim:ts=4:sw=4:expandtab
# IPC frames may arrive in arbitrary pieces. i3 must keep per-client state,
# never block on one client, and drop clients which violate the protocol.
use i3test;
use IO::Socket::UNIX;
use Socket qw(SOCK_STREAM);

sub client {
    return IO::Socket::UNIX->new(Peer => get_socket_path(), Type => SOCK_STREAM)
        || die "connect: $!";
}

sub frame {
    my ($type, $payload) = @_;
    return 'i3-ipc' . pack('LL', length($payload), $type) . $payload;
}

sub readable {
    my ($sock, $timeout) = @_;
    vec(my $bits = '', fileno($sock), 1) = 1;
    return select($bits, undef, undef, $timeout) > 0;
}

sub read_exactly {
    my ($sock, $len) = @_;
    my $buf = '';
    while (length($buf) < $len) {
        return undef unless readable($sock, 2);
        return undef unless $sock->sysread($buf, $len - length($buf), length($buf));
    }
    return $buf;
}

# Returns (type, payload), or an empty list if no complete reply arrives.
sub reply {
    my ($sock) = @_;
    my $header = read_exactly($sock, 14) // return;
    my ($len, $type) = unpack('x6LL', $header);
    my $payload = read_exactly($sock, $len) // return;
    return ($type, $payload);
}

# One byte at a time, with pauses inside both the header and the payload.
my $slow = client();
for my $byte (split //, frame(10, 'hello')) {
    $slow->syswrite($byte);
    select(undef, undef, undef, 0.02);
}
my ($type, $payload) = reply($slow);
is($type, 10, 'fragmented SEND_TICK is answered');

# Two frames in a single write.
$slow->syswrite(frame(7, '') . frame(1, ''));
($type) = reply($slow);
is($type, 7, 'first pipelined reply');
($type) = reply($slow);
is($type, 1, 'second pipelined reply');

# A client stalled mid-header and one stalled mid-payload delay nobody, and both
# can finish their message later.
my $msg = frame(10, 'resume');
my @stalled = (client(), client());
my @cut = (3, 16);
$stalled[$_]->syswrite(substr($msg, 0, $cut[$_])) for 0, 1;
my $other = client();
$other->syswrite(frame(7, ''));
ok(readable($other, 2), 'other clients are served immediately');
for (0, 1) {
    $stalled[$_]->syswrite(substr($msg, $cut[$_]));
    ($type) = reply($stalled[$_]);
    is($type, 10, "stalled client $_ resumes without losing framing");
}

sub is_disconnected {
    my ($data, $name) = @_;
    my $sock = client();
    $sock->syswrite($data);
    ok(readable($sock, 2) && !$sock->sysread(my $buf, 1), $name);
}

is_disconnected('x' x 14, 'bad magic is rejected');
is_disconnected('i3-ipc' . pack('LL', 0xFFFFFFFF, 0), 'oversized frame is rejected');

# Hang up in the middle of a frame.
my $gone = client();
$gone->syswrite(substr($msg, 0, 16));
close($gone);

# Invalid JSON for the handlers which parse it.
for my $handler_type (2, 11) {
    for my $junk ('', '{', '[1,', "\0\xff" x 50, '[' x 10000) {
        my $sock = client();
        $sock->syswrite(frame($handler_type, $junk));
        reply($sock);
    }
}

# A large reply to a client which reads late exercises partial writes.
my $late = client();
my $big = 'a' x (4 * 1024 * 1024);
my $subscriber = client();
$subscriber->syswrite(frame(2, '["tick"]'));
reply($subscriber);
reply($subscriber);
$late->blocking(1);
my $out = frame(10, $big);
my $sent = 0;
while ($sent < length($out)) {
    $sent += $late->syswrite($out, length($out) - $sent, $sent) // last;
}
select(undef, undef, undef, 0.5);
($type, $payload) = reply($subscriber);
cmp_ok(length($payload // ''), '>', length($big), 'large event arrives whole');

does_i3_live;

done_testing;
