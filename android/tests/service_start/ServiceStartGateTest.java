import com.zephyr.mobile.ServiceStartGate;
import java.util.concurrent.CompletableFuture;

public class ServiceStartGateTest {
    public static void main(String[] args) {
        ServiceStartGate gate = new ServiceStartGate();
        CompletableFuture<Boolean> first = gate.reserve();
        CompletableFuture<Boolean> second = gate.reserve();
        if (!gate.hasPending() || first.isDone()) throw new AssertionError();
        gate.fail(first);
        if (first.join() || !gate.hasPending() || second.isDone()) throw new AssertionError();
        gate.release(first);
        if (!gate.hasPending()) throw new AssertionError();
        gate.signal(true);
        if (!second.join() || !gate.hasPending()) throw new AssertionError();
        gate.release(second);
        gate.release(second);
        if (gate.hasPending()) throw new AssertionError();
        CompletableFuture<Boolean> timeout = gate.reserve();
        gate.release(timeout);
        gate.signal(true);
        if (gate.hasPending() || timeout.isDone()) throw new AssertionError();
        var tickets = java.util.Collections.synchronizedList(new java.util.ArrayList<CompletableFuture<Boolean>>());
        var threads = new java.util.ArrayList<Thread>();
        for (int i = 0; i < 32; ++i) {
            Thread t = new Thread(() -> tickets.add(gate.reserve()));
            threads.add(t); t.start();
        }
        for (Thread t : threads) try { t.join(); } catch (InterruptedException e) { throw new AssertionError(e); }
        if (tickets.size() != 32 || !gate.hasPending()) throw new AssertionError();
        gate.signal(true);
        for (var ticket : tickets) { if (!ticket.join()) throw new AssertionError(); gate.release(ticket); }
        if (gate.hasPending()) throw new AssertionError();
        System.out.println("Service start gate passed");
    }
}
