# Mini 2: Multi-process Shared Memory Coherency

## Research Statement

Mini 2 tries to answer questions about the implementation of the MPI shared memory API, how it can span multiple hosts, and how it can be used in modern back-office architectures.

## Research Objective

- OpenMPI shared memory is an implementation of Partitioned Global Address Space (PGAS), or OpenSHMEM.
- Our research and investigation take us into distributed addresses (memory) and service fabrics. There are parallels to caches, but we are not looking to recreate service entities like Memcached, Redis, or Ignite. Rather, we want to create distributed shared memory.
- Why not a cache?
  - Cache services use a client-server model and centralized communication design.
  - A cache shares data between one endpoint and another through a third-party server, incurring latency (two hops versus one hop) and memory pressure from translating data from transport format to application format.
- We are interested in PGAS one-way communication: a client updates memory without the server receiving a message (see the PGAS documentation).

## Approach

- Using an implementation of PGAS/OpenSHMEM and a non-JSON/web communication package (e.g., gRPC or Thrift), explore the practical aspects of using PGAS along with remote procedures.
- There are several sources of OpenSHMEM code (e.g., GitHub) other than the OpenMPI project.
- OpenMPI cannot be used for this effort, but it may be reverse engineered or investigated to understand the functionality of MPI's implementation.

## Takeaway Skills and Concepts

1. **Transferring concepts:** Interpreting existing code and building anew while accounting for the corner cases and assumptions of the former environment.
2. **Creating a back-end communication stack:** What goes into a stack is deliberate. Consider dependency complexity versus bespoke implementation.
3. **Peer-based, no-single-point-of-failure design:** Gain experience designing systems without a single point of failure.

## Final Goal

- Create a shared memory service-layer tool for performance and scaling.
- Build a library (subcomponent) for services (processes).
- This is not a REST technology or a WebSocket.
- Consider this effort as developing a back-end feature that developers will use to create capabilities.
- Design capabilities with the needs of other developers who will use the package (library) in mind.

## Tools

- When building a package or mini-stack, be careful about the dependencies introduced for the mini.
- A smaller footprint and dependency chain are of the highest priority for grading. Be careful about what you choose to do.

## Tips

- Refer to the OpenMPI codebase as a blueprint. With thousands of developers and years of field experience invested in it, there is a wealth of information to extract. Consider the concepts, but do not copy the actual code. Consider not only the features, but also the error checking and rules.
- Critical thinking is your greatest asset. Do not let AI slop degrade your skills; use AI when you get stuck.

## Language

C++

## Communication

Communication will be needed between processes. Consider what this means. We will look at gRPC because we need something to teach with; however, there are other stacks to choose from (e.g., Apache projects).

## Third-party Dependencies

This is a sub-part of communication. Because we are looking at peer-based solutions, we do not want to introduce a common or single point of failure. Message queue (MQ) technology is out; do not use it. Databases (SQL or NoSQL) and cache-based solutions are also out.

If these alternatives crossed your mind, that is good: thinking about similarities to other systems is important. However, they are on the do-not-use list. The team's management is taking a Not-Invented-Here approach because deployment footprint is critical for success.

## Environment

Testing and verification must use two or more computers on a network. This can be achieved in several ways:

- Cloud-based testing.
- Networking your laptops. Equipment will be provided to allow you to create a local network.
- Wi-Fi ad hoc networks are not allowed. The only exception is a mobile network.

## Considerations

1. How practical is PGAS use in a service fabric or with lightweight communication frameworks such as gRPC or Thrift?
2. What types of applications do you need? How can you determine their worth?
3. What are the key performance and adoption concepts?
4. What criteria should be measured?
5. How do you normalize a problem so it can be measured objectively and quantitatively?
6. Scaling and veracity: How can you verify scaling? What does it mean to scale?
7. What is the cost of adoption and ownership?
8. How easy is it for a developer to use your package?
9. What is the cost of change? What is the cost of sunsetting the package?
10. Should the package support multiple languages? If so, which ones?

## Mini 2 Deliverables

1. **Code:** Deliver a library (`.a` or `.so`) plus a number of test cases to understand practical applications of PGAS.
2. **Report:** Include citations and justification for the design.
3. **Presentation and demonstration:** Continue with the single-slide presentation and add live demonstrations. Teams will walk around to see and discuss what others have created, similar to a tech fair combined with a code camp. Sell your work.

## References

- [Partitioned global address space](https://en.wikipedia.org/wiki/Partitioned_global_address_space)
- OpenSHMEM
- [Sandia OpenSHMEM (SOS)](https://github.com/Sandia-OpenSHMEM/SOS)
- [OpenSHMEM documentation](https://docs.open-mpi.org/en/main/man-openshmem/man3/OpenSHMEM.3.html)
