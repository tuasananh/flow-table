#!/usr/bin/env python3
import argparse
import random
import sys
import time

try:
    from tqdm import tqdm
except ImportError:
    # Graceful fallback if tqdm is not installed
    def tqdm(iterable, *args, **kwargs):
        return iterable

def main():
    try:
        from scapy.all import IP, TCP, UDP, Ether, PcapWriter
    except ImportError:
        print("Error: scapy library not found. Please install it using:")
        print("  sudo apt install -y python3-scapy  (system-wide)")
        print("  or")
        print("  pip3 install scapy                 (virtual env / user space)")
        sys.exit(1)

    parser = argparse.ArgumentParser(
        description="Generate a configurable synthetic PCAP traffic file for FlowTable testing.",
        formatter_class=argparse.ArgumentDefaultsHelpFormatter
    )
    
    parser.add_argument("-n", "--packets", type=int, default=20000,
                        help="Total number of packets to generate")
    parser.add_argument("-f", "--flows", type=int, default=1000,
                        help="Number of unique flows (5-tuples) to generate")
    parser.add_argument("-o", "--output", type=str, default="traffic.pcap",
                        help="Output PCAP file path")
    parser.add_argument("-p", "--proto", type=str, choices=["all", "tcp", "udp"], default="all",
                        help="Protocols to generate")
    parser.add_argument("--pps", type=int, default=10000,
                        help="Simulated Packets Per Second (controls packet timestamps)")
    parser.add_argument("--seed", type=int, default=None,
                        help="Random seed for reproducible traffic generation")
    
    args = parser.parse_args()

    if args.seed is not None:
        random.seed(args.seed)

    if args.flows > args.packets:
        print(f"Warning: Number of flows ({args.flows}) is greater than number of packets ({args.packets}).")
        print(f"Adjusting number of unique flows to match number of packets ({args.packets}).")
        args.flows = args.packets

    print(f"Configuring traffic generation:")
    print(f"  - Total Packets      : {args.packets}")
    print(f"  - Unique Flows       : {args.flows}")
    print(f"  - Target Protocol(s) : {args.proto.upper()}")
    print(f"  - Simulated Rate     : {args.pps} PPS")
    print(f"  - Output File        : {args.output}")
    if args.seed is not None:
        print(f"  - Random Seed        : {args.seed}")
    print("Generating unique flow pool...")

    # Step 1: Pre-generate unique flows (5-tuples)
    unique_flows = set()
    attempts = 0
    max_attempts = args.flows * 100
    
    while len(unique_flows) < args.flows and attempts < max_attempts:
        attempts += 1
        src_ip = f"10.0.{random.randint(0, 255)}.{random.randint(1, 254)}"
        dst_ip = f"192.168.{random.randint(0, 255)}.{random.randint(1, 254)}"
        src_port = random.randint(1024, 65535)
        
        if args.proto == 'tcp':
            proto = 'TCP'
        elif args.proto == 'udp':
            proto = 'UDP'
        else:
            proto = random.choice(['TCP', 'UDP', 'OTHER'])
            
        if proto == 'TCP':
            # Mix in common ports
            dst_port = random.choice([80, 443, 22, random.randint(1024, 65535)])
        elif proto == 'UDP':
            dst_port = random.choice([53, random.randint(1024, 65535)])
        else:
            dst_port = 0
            
        unique_flows.add((src_ip, dst_ip, src_port, dst_port, proto))

    flows = list(unique_flows)
    actual_flows = len(flows)
    if actual_flows < args.flows:
        print(f"Warning: Only generated {actual_flows} unique flows due to generation limits.")

    print(f"Writing packets to {args.output}...")
    start_time = time.time()
    time_step = 1.0 / args.pps

    with PcapWriter(args.output, append=False, sync=False) as writer:
        for i in tqdm(range(args.packets), desc="Generating packets", unit="pkt"):
            # Pick a flow from our pool
            # First ensure every flow is used at least once if possible
            if i < actual_flows:
                src_ip, dst_ip, src_port, dst_port, proto = flows[i]
            else:
                src_ip, dst_ip, src_port, dst_port, proto = random.choice(flows)
            
            if proto == 'TCP':
                pkt = Ether()/IP(src=src_ip, dst=dst_ip)/TCP(sport=src_port, dport=dst_port)
            elif proto == 'UDP':
                pkt = Ether()/IP(src=src_ip, dst=dst_ip)/UDP(sport=src_port, dport=dst_port)
            else:
                pkt = Ether()/IP(src=src_ip, dst=dst_ip)
                
            # Set packet timestamp according to target PPS
            pkt.time = start_time + i * time_step
            writer.write(pkt)

    print("Done!")

if __name__ == "__main__":
    main()
