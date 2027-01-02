#!perl
# vim:ts=4:sw=4:expandtab
# A malformed bar configuration or outputs reply must leave i3bar’s previous
# state untouched, and later valid ones must still apply.
use i3test i3_autostart => 0;
use IO::Socket::UNIX;
use Socket qw(SOCK_STREAM);
use File::Temp qw(tempdir);
use X11::XCB qw(:all);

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

sub push_frame {
    my ($type, $payload) = @_;
    $conn->syswrite('i3-ipc' . pack('LL', length($payload), $type) . $payload);
    select(undef, undef, undef, 0.5);
    # Discard whatever i3bar asked for in the meantime.
    vec(my $bits = '', fileno($conn), 1) = 1;
    $conn->sysread(my $requests, 65536) if select($bits, undef, undef, 0);
}

sub config {
    my ($extra) = @_;
    return qq({"id":"bar-0","mode":"dock","hidden_state":"hide","position":"top",$extra});
}

sub window_name {
    my ($id) = @_;
    my $cookie = $x->get_property(
        0,
        $id,
        $x->atom(name => 'WM_NAME')->id,
        GET_PROPERTY_TYPE_ANY,
        0,
        256
    );
    my $reply = $x->get_property_reply($cookie->{sequence});
    return $reply->{value_len} ? $reply->{value} : '';
}

sub bar_height {
    for my $id (@{$x->get_query_tree_children($x->get_root_window()) // []}) {
        next unless window_name($id) eq 'i3bar for output fake-0';
        my $cookie = $x->get_geometry($id);
        my $geometry = $x->get_geometry_reply($cookie->{sequence});
        return $geometry->{height};
    }
    return 0;
}

my $outputs = '[{"name":"fake-0","active":true,"primary":false,'
            . '"rect":{"x":0,"y":0,"width":1024,"height":768},"current_workspace":"1"}]';
my ($BAR_CONFIG, $OUTPUTS, $UPDATE) = (6, 3, 0x80000004);

push_frame($BAR_CONFIG, config('"bar_height":33'));
push_frame($OUTPUTS, $outputs);
is(bar_height(), 33, 'bar is shown with the configured height');

for my $bad (
    substr(config('"bar_height":50'), 0, -1),    # truncated
    config('"bar_height":"tall"'),               # wrong type
    config('"bar_height":50') . 'x',             # trailing garbage
    '[]', '{"id":"bar-0"',
) {
    push_frame($UPDATE, $bad);
    is(bar_height(), 33, "configuration kept after: $bad");
}

for my $bad (
    substr($outputs, 0, -1),
    '{}', '[true]',
    '[{"active":true}]',    # no name
    '[{"name":"fake-0","active":"yes"}]',
) {
    push_frame($OUTPUTS, $bad);
    is(bar_height(), 33, "bar kept after outputs reply: $bad");
}

push_frame($UPDATE, config('"bar_height":41'));
push_frame($OUTPUTS, $outputs);
is(bar_height(), 41, 'a later valid configuration is applied');

kill 'TERM', $pid;
waitpid($pid, 0);

done_testing;
