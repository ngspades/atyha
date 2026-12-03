# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# A FIFO of slow computations (CPace, BIP-340 signatures) run one at a time on
# the WorkerThreadPool, so the frame is not blocked. Each job is a pure
# callable (no scene tree, no shared state) and a continuation called on the
# polling thread with its result. On builds without threads the pool runs the
# job on the calling thread, which still works (one hitch per job).
extends RefCounted

var _queue: Array = []  # [work: Callable, done: Callable]
var _task := -1
var _result: Array = [null]
var _done: Callable


func add(work: Callable, done: Callable) -> void:
	_queue.append([work, done])


func busy() -> bool:
	return _task >= 0 or not _queue.is_empty()


## call every frame: finishes the running job, starts the next
func poll() -> void:
	if _task >= 0:
		if not WorkerThreadPool.is_task_completed(_task):
			return
		WorkerThreadPool.wait_for_task_completion(_task)
		_task = -1
		var r = _result[0]
		var done := _done
		_done = Callable()  # the continuation holds its owner: do not keep it
		_result = [null]
		done.call(r)
	if _task < 0 and not _queue.is_empty():
		var job: Array = _queue.pop_front()
		var work: Callable = job[0]
		_done = job[1]
		var box := [null]
		_result = box
		_task = WorkerThreadPool.add_task(func(): box[0] = work.call())


## drops what has not started; waits for the running job (it is short)
func clear() -> void:
	_queue.clear()
	if _task >= 0:
		WorkerThreadPool.wait_for_task_completion(_task)
		_task = -1
	_done = Callable()
	_result = [null]
