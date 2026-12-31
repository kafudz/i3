#!perl
# vim:ts=4:sw=4:expandtab
# Verifies that malformed window properties and stalled IPC clients neither
# crash i3 (run with ASan to catch out-of-bounds reads) nor hang it.
use i3test;
use X11::XCB qw(PROP_MODE_REPLACE);
use IO::Socket::UNIX;
use Socket qw(SOCK_STREAM);

fresh_workspace;

sub open_with_property {
    my ($name, $type, $format, $count, $data) = @_;
    return open_window(
        before_map => sub {
            my ($window) = @_;
            $x->change_property(
                PROP_MODE_REPLACE,
                $window->id,
                $x->atom(name => $name)->id,
                $x->atom(name => $type)->id,
                $format, $count, $data,
            );
            $x->flush;
        });
}

# Shorter than the five CARDINALs which the property is supposed to hold.
open_with_property('_MOTIF_WM_HINTS', 'CARDINAL', 32, 1, pack('L', 2));
# Atom lists with the wrong format.
open_with_property('_NET_WM_WINDOW_TYPE', 'ATOM', 8, 16, "\0" x 16);
open_with_property('_NET_WM_STATE', 'ATOM', 8, 16, "\0" x 16);
sync_with_i3;
does_i3_live;

# Announce a payload and never send it.
my $sock = IO::Socket::UNIX->new(Peer => get_socket_path(), Type => SOCK_STREAM)
    or die "connect: $!";
$sock->syswrite('i3-ipc' . pack('LL', 100, 0));

sleep 1;

# A raw socket, so that the check cannot be satisfied by anything cached.
my $probe = IO::Socket::UNIX->new(Peer => get_socket_path(), Type => SOCK_STREAM)
    or die "connect: $!";
$probe->syswrite('i3-ipc' . pack('LL', 0, 7));
vec(my $readable = '', fileno($probe), 1) = 1;
ok(select($readable, undef, undef, 15) > 0,
   'i3 still answers IPC while a client stalls mid-message');
close($probe);
close($sock);

done_testing;
